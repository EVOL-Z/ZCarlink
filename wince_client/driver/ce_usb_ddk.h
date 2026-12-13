/*
 * ce_usb_ddk.h - Clean-room WinCE 5.0/6.0 (ARMv4I) USBD & Stream Driver ABI
 * Author: EVOLZ
 * License: MIT
 *
 * Based strictly on public Microsoft Windows CE 5.0/6.0 USBD client driver
 * interface specifications (USBDI) and USB 2.0 specification descriptors.
 * Zero dependency on proprietary WDK/Platform Builder headers.
 */
#ifndef CE_USB_DDK_H
#define CE_USB_DDK_H

#include <windows.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ===================== Standard USB 2.0 Constants ===================== */
#define USB_ENDPOINT_DIRECTION_MASK      0x80U
#define USB_ENDPOINT_TYPE_MASK           0x03U
#define USB_ENDPOINT_TYPE_CONTROL        0x00U
#define USB_ENDPOINT_TYPE_ISOCHRONOUS    0x01U
#define USB_ENDPOINT_TYPE_BULK           0x02U
#define USB_ENDPOINT_TYPE_INTERRUPT      0x03U

#define USB_ENDPOINT_DIRECTION_IN(addr)  (((addr) & USB_ENDPOINT_DIRECTION_MASK) != 0)
#define USB_ENDPOINT_DIRECTION_OUT(addr) (((addr) & USB_ENDPOINT_DIRECTION_MASK) == 0)

/* Android ADB USB Interface Class/SubClass/Protocol */
#define ADB_USB_CLASS                    0xFFU
#define ADB_USB_SUBCLASS                 0x42U
#define ADB_USB_PROTOCOL                 0x01U

/* ===================== WinCE USBD Transfer Flags ===================== */
#define USB_IN_TRANSFER                  0x00000080UL
#define USB_OUT_TRANSFER                 0x00000000UL
#define USB_NO_WAIT                      0x00000100UL
#define USB_SHORT_TRANSFER_OK            0x00000200UL
#define USB_START_ISOCH_ASAP             0x00000400UL
#define USB_COMPRESS_ISOCH               0x00000800UL
#define USB_SEND_TO_DEVICE               0x00001000UL
#define USB_SEND_TO_INTERFACE            0x00002000UL
#define USB_SEND_TO_ENDPOINT             0x00004000UL
#define USB_DONT_BLOCK_FOR_MEM           0x00008000UL

/* ===================== WinCE USBD Error Codes ===================== */
#define USB_NO_ERROR                     0x00000000UL
#define USB_CRC_ERROR                    0x00000001UL
#define USB_BIT_STUFFING_ERROR           0x00000002UL
#define USB_DATA_TOGGLE_MISMATCH_ERROR   0x00000003UL
#define USB_STALL_ERROR                  0x00000004UL
#define USB_DEVICE_NOT_RESPONDING_ERROR  0x00000005UL
#define USB_CANCELED_ERROR               0x00000100UL

/* ===================== WinCE USBD Notifications ===================== */
#define USB_CLOSE_DEVICE                 1UL
#define USB_NO_INFO                      0xFFFFFFFFUL

/* ===================== WinCE USBD Handle Types ===================== */
typedef LPVOID USB_HANDLE;
typedef LPVOID USB_PIPE;
typedef LPVOID USB_TRANSFER;

typedef DWORD (WINAPI *LPTRANSFER_NOTIFY_ROUTINE)(LPVOID lpvNotifyParameter);
typedef BOOL  (WINAPI *LPDEVICE_NOTIFY_ROUTINE)(LPVOID lpvNotifyParameter,
                                                DWORD dwCode,
                                                LPDWORD *dwInfo1,
                                                LPDWORD *dwInfo2,
                                                LPDWORD *dwInfo3,
                                                LPDWORD *dwInfo4);

/* ===================== Standard USB 2.0 Descriptors ===================== */
#pragma pack(push, 1)
typedef struct _CE_USB_DEVICE_DESCRIPTOR {
    UCHAR  bLength;
    UCHAR  bDescriptorType;
    USHORT bcdUSB;
    UCHAR  bDeviceClass;
    UCHAR  bDeviceSubClass;
    UCHAR  bDeviceProtocol;
    UCHAR  bMaxPacketSize0;
    USHORT idVendor;
    USHORT idProduct;
    USHORT bcdDevice;
    UCHAR  iManufacturer;
    UCHAR  iProduct;
    UCHAR  iSerialNumber;
    UCHAR  bNumConfigurations;
} CE_USB_DEVICE_DESCRIPTOR;

typedef struct _CE_USB_CONFIGURATION_DESCRIPTOR {
    UCHAR  bLength;
    UCHAR  bDescriptorType;
    USHORT wTotalLength;
    UCHAR  bNumInterfaces;
    UCHAR  bConfigurationValue;
    UCHAR  iConfiguration;
    UCHAR  bmAttributes;
    UCHAR  MaxPower;
} CE_USB_CONFIGURATION_DESCRIPTOR;

typedef struct _CE_USB_INTERFACE_DESCRIPTOR {
    UCHAR  bLength;
    UCHAR  bDescriptorType;
    UCHAR  bInterfaceNumber;
    UCHAR  bAlternateSetting;
    UCHAR  bNumEndpoints;
    UCHAR  bInterfaceClass;
    UCHAR  bInterfaceSubClass;
    UCHAR  bInterfaceProtocol;
    UCHAR  iInterface;
} CE_USB_INTERFACE_DESCRIPTOR;

typedef struct _CE_USB_ENDPOINT_DESCRIPTOR {
    UCHAR  bLength;
    UCHAR  bDescriptorType;
    UCHAR  bEndpointAddress;
    UCHAR  bmAttributes;
    USHORT wMaxPacketSize;
    UCHAR  bInterval;
} CE_USB_ENDPOINT_DESCRIPTOR;
#pragma pack(pop)

/* ===================== WinCE USBD Tree Structures (ARMv4I 4-byte aligned) ===================== */
typedef struct _CE_USB_ENDPOINT {
    DWORD                      dwCount;
    CE_USB_ENDPOINT_DESCRIPTOR Descriptor;
    LPVOID                     lpvExtended;
} CE_USB_ENDPOINT;
typedef const CE_USB_ENDPOINT *LPCCE_USB_ENDPOINT;

typedef struct _CE_USB_INTERFACE {
    DWORD                       dwCount;
    CE_USB_INTERFACE_DESCRIPTOR Descriptor;
    LPVOID                      lpvExtended;
    LPCCE_USB_ENDPOINT          lpEndpoints;
} CE_USB_INTERFACE;
typedef const CE_USB_INTERFACE *LPCCE_USB_INTERFACE;

typedef struct _CE_USB_CONFIGURATION {
    DWORD                           dwCount;
    CE_USB_CONFIGURATION_DESCRIPTOR Descriptor;
    LPVOID                          lpvExtended;
    DWORD                           dwNumInterfaces;
    LPCCE_USB_INTERFACE             lpInterfaces;
} CE_USB_CONFIGURATION;
typedef const CE_USB_CONFIGURATION *LPCCE_USB_CONFIGURATION;

typedef struct _CE_USB_DEVICE {
    DWORD                    dwCount;
    CE_USB_DEVICE_DESCRIPTOR Descriptor;
    LPCCE_USB_CONFIGURATION  lpConfigs;
    LPCCE_USB_CONFIGURATION  lpActiveConfig;
} CE_USB_DEVICE;
typedef const CE_USB_DEVICE *LPCCE_USB_DEVICE;

typedef struct _CE_USB_DRIVER_SETTINGS {
    DWORD dwCount;
    DWORD dwVendorId;
    DWORD dwProductId;
    DWORD dwReleaseNumber;
    DWORD dwDeviceClass;
    DWORD dwDeviceSubClass;
    DWORD dwDeviceProtocol;
    DWORD dwInterfaceClass;
    DWORD dwInterfaceSubClass;
    DWORD dwInterfaceProtocol;
} CE_USB_DRIVER_SETTINGS;
typedef const CE_USB_DRIVER_SETTINGS *LPCCE_USB_DRIVER_SETTINGS;

/* ===================== WinCE 5.0/6.0 USB_FUNCS Function Table ===================== */
typedef void (WINAPI *LPGET_USBD_VERSION)(LPDWORD lpdwMajorVersion, LPDWORD lpdwMinorVersion);
typedef HKEY (WINAPI *LPOPEN_CLIENT_REGISTRY_KEY)(LPCWSTR szUniqueDriverId);
typedef BOOL (WINAPI *LPREGISTER_NOTIFICATION_ROUTINE)(USB_HANDLE hDevice,
                                                       LPDEVICE_NOTIFY_ROUTINE lpNotifyRoutine,
                                                       LPVOID lpvNotifyParameter);
typedef BOOL (WINAPI *LPUN_REGISTER_NOTIFICATION_ROUTINE)(USB_HANDLE hDevice,
                                                          LPDEVICE_NOTIFY_ROUTINE lpNotifyRoutine,
                                                          LPVOID lpvNotifyParameter);
typedef BOOL (WINAPI *LPLOAD_GENERIC_INTERFACE_DRIVER)(USB_HANDLE hDevice,
                                                       LPCCE_USB_INTERFACE lpInterface);
typedef BOOL (WINAPI *LPTRANSLATE_STRING_DESCR)(LPCVOID lpStringDesc,
                                                LPWSTR szString,
                                                DWORD cchString);
typedef LPCCE_USB_INTERFACE (WINAPI *LPFIND_INTERFACE)(LPCCE_USB_DEVICE lpDevice,
                                                       UCHAR bInterfaceNumber,
                                                       UCHAR bAlternateSetting);
typedef BOOL (WINAPI *LPGET_FRAME_NUMBER)(USB_HANDLE hDevice, LPDWORD lpdwFrameNumber);
typedef BOOL (WINAPI *LPGET_FRAME_LENGTH)(USB_HANDLE hDevice, USHORT *lpuFrameLength);
typedef BOOL (WINAPI *LPTAKE_FRAME_LENGTH_CONTROL)(USB_HANDLE hDevice);
typedef BOOL (WINAPI *LPSET_FRAME_LENGTH)(USB_HANDLE hDevice, HANDLE hEvent, USHORT uFrameLength);
typedef BOOL (WINAPI *LPRELEASE_FRAME_LENGTH_CONTROL)(USB_HANDLE hDevice);
typedef LPCCE_USB_DEVICE (WINAPI *LPGET_DEVICE_INFO)(USB_HANDLE hDevice);
typedef USB_TRANSFER (WINAPI *LPISSUE_VENDOR_TRANSFER)(USB_HANDLE hDevice,
                                                       LPTRANSFER_NOTIFY_ROUTINE lpStartAddress,
                                                       LPVOID lpvNotifyParameter,
                                                       DWORD dwFlags,
                                                       LPVOID lpControlHeader,
                                                       LPVOID lpvBuffer,
                                                       ULONG uBufferPhysicalAddress);
typedef USB_TRANSFER (WINAPI *LPGET_INTERFACE)(USB_HANDLE hDevice,
                                               LPTRANSFER_NOTIFY_ROUTINE lpStartAddress,
                                               LPVOID lpvNotifyParameter,
                                               DWORD dwFlags,
                                               UCHAR bInterfaceNumber,
                                               PUCHAR lpvAlternateSetting);
typedef USB_TRANSFER (WINAPI *LPSET_INTERFACE)(USB_HANDLE hDevice,
                                               LPTRANSFER_NOTIFY_ROUTINE lpStartAddress,
                                               LPVOID lpvNotifyParameter,
                                               DWORD dwFlags,
                                               UCHAR bInterfaceNumber,
                                               UCHAR bAlternateSetting);
typedef USB_TRANSFER (WINAPI *LPGET_DESCRIPTOR)(USB_HANDLE hDevice,
                                                LPTRANSFER_NOTIFY_ROUTINE lpStartAddress,
                                                LPVOID lpvNotifyParameter,
                                                DWORD dwFlags,
                                                UCHAR bType,
                                                UCHAR bIndex,
                                                WORD wLanguage,
                                                WORD wLength,
                                                LPVOID lpvBuffer);
typedef USB_TRANSFER (WINAPI *LPSET_DESCRIPTOR)(USB_HANDLE hDevice,
                                                LPTRANSFER_NOTIFY_ROUTINE lpStartAddress,
                                                LPVOID lpvNotifyParameter,
                                                DWORD dwFlags,
                                                UCHAR bType,
                                                UCHAR bIndex,
                                                WORD wLanguage,
                                                WORD wLength,
                                                LPVOID lpvBuffer);
typedef USB_TRANSFER (WINAPI *LPSET_FEATURE)(USB_HANDLE hDevice,
                                             LPTRANSFER_NOTIFY_ROUTINE lpStartAddress,
                                             LPVOID lpvNotifyParameter,
                                             DWORD dwFlags,
                                             WORD wFeature,
                                             UCHAR bIndex);
typedef USB_TRANSFER (WINAPI *LPCLEAR_FEATURE)(USB_HANDLE hDevice,
                                               LPTRANSFER_NOTIFY_ROUTINE lpStartAddress,
                                               LPVOID lpvNotifyParameter,
                                               DWORD dwFlags,
                                               WORD wFeature,
                                               UCHAR bIndex);
typedef USB_TRANSFER (WINAPI *LPGET_STATUS)(USB_HANDLE hDevice,
                                            LPTRANSFER_NOTIFY_ROUTINE lpStartAddress,
                                            LPVOID lpvNotifyParameter,
                                            DWORD dwFlags,
                                            UCHAR bIndex,
                                            LPWORD lpwStatus);
typedef USB_TRANSFER (WINAPI *LPSYNC_FRAME)(USB_HANDLE hDevice,
                                            LPTRANSFER_NOTIFY_ROUTINE lpStartAddress,
                                            LPVOID lpvNotifyParameter,
                                            DWORD dwFlags,
                                            UCHAR bEndpoint,
                                            LPWORD lpwFrame);
typedef USB_PIPE (WINAPI *LPOPEN_PIPE)(USB_HANDLE hDevice,
                                       const CE_USB_ENDPOINT_DESCRIPTOR *lpEndpointDescriptor);
typedef BOOL (WINAPI *LPABORT_PIPE_TRANSFERS)(USB_PIPE hPipe, DWORD dwFlags);
typedef BOOL (WINAPI *LPRESET_PIPE)(USB_PIPE hPipe);
typedef BOOL (WINAPI *LPCLOSE_PIPE)(USB_PIPE hPipe);
typedef BOOL (WINAPI *LPIS_PIPE_HALTED)(USB_PIPE hPipe, LPBOOL lpbHalted);
typedef USB_TRANSFER (WINAPI *LPISSUE_CONTROL_TRANSFER)(USB_PIPE hPipe,
                                                        LPTRANSFER_NOTIFY_ROUTINE lpStartAddress,
                                                        LPVOID lpvNotifyParameter,
                                                        DWORD dwFlags,
                                                        LPCVOID lpvControlHeader,
                                                        DWORD dwBufferSize,
                                                        LPVOID lpvBuffer,
                                                        ULONG uBufferPhysicalAddress);
typedef USB_TRANSFER (WINAPI *LPISSUE_BULK_TRANSFER)(USB_PIPE hPipe,
                                                     LPTRANSFER_NOTIFY_ROUTINE lpStartAddress,
                                                     LPVOID lpvNotifyParameter,
                                                     DWORD dwFlags,
                                                     DWORD dwBufferSize,
                                                     LPVOID lpvBuffer,
                                                     ULONG uBufferPhysicalAddress);
typedef USB_TRANSFER (WINAPI *LPISSUE_INTERRUPT_TRANSFER)(USB_PIPE hPipe,
                                                          LPTRANSFER_NOTIFY_ROUTINE lpStartAddress,
                                                          LPVOID lpvNotifyParameter,
                                                          DWORD dwFlags,
                                                          DWORD dwBufferSize,
                                                          LPVOID lpvBuffer,
                                                          ULONG uBufferPhysicalAddress);
typedef USB_TRANSFER (WINAPI *LPISSUE_ISOCH_TRANSFER)(USB_PIPE hPipe,
                                                      LPTRANSFER_NOTIFY_ROUTINE lpStartAddress,
                                                      LPVOID lpvNotifyParameter,
                                                      DWORD dwFlags,
                                                      DWORD dwStartingFrame,
                                                      DWORD dwFrames,
                                                      const DWORD *aLengths,
                                                      LPVOID lpvBuffer,
                                                      ULONG uBufferPhysicalAddress);
typedef BOOL (WINAPI *LPIS_TRANSFER_COMPLETE)(USB_TRANSFER hTransfer);
typedef BOOL (WINAPI *LPGET_TRANSFER_STATUS)(USB_TRANSFER hTransfer,
                                             LPDWORD lpdwBytesTransferred,
                                             LPDWORD lpdwError);
typedef BOOL (WINAPI *LPGET_ISOCH_RESULTS)(USB_TRANSFER hTransfer,
                                           DWORD cFrames,
                                           LPDWORD lpdwBytesTransferred,
                                           LPDWORD lpdwErrors);
typedef BOOL (WINAPI *LPABORT_TRANSFER)(USB_TRANSFER hTransfer, DWORD dwFlags);
typedef BOOL (WINAPI *LPCLOSE_TRANSFER)(USB_TRANSFER hTransfer);
typedef BOOL (WINAPI *LPRESET_DEFAULT_PIPE)(USB_HANDLE hDevice);
typedef BOOL (WINAPI *LPIS_DEFAULT_PIPE_HALTED)(USB_HANDLE hDevice, LPBOOL lpbHalted);
typedef BOOL (WINAPI *LPDISABLE_DEVICE)(USB_HANDLE hDevice, BOOL fResetDevice, UCHAR bInterfaceNumber);
typedef BOOL (WINAPI *LPSUSPEND_DEVICE)(USB_HANDLE hDevice, UCHAR bInterfaceNumber);
typedef BOOL (WINAPI *LPRESUME_DEVICE)(USB_HANDLE hDevice, UCHAR bInterfaceNumber);

/* Exact Microsoft WinCE 5.0/6.0 usbdi.h _USB_FUNCS layout (42 slots, 168 bytes) */
typedef struct _CE_USB_FUNCS {
    DWORD                              dwCount;
    LPGET_USBD_VERSION                 lpGetUSBDVersion;
    LPOPEN_CLIENT_REGISTRY_KEY         lpOpenClientRegistyKey;
    LPREGISTER_NOTIFICATION_ROUTINE    lpRegisterNotificationRoutine;
    LPUN_REGISTER_NOTIFICATION_ROUTINE lpUnRegisterNotificationRoutine;
    LPLOAD_GENERIC_INTERFACE_DRIVER    lpLoadGenericInterfaceDriver;
    LPTRANSLATE_STRING_DESCR           lpTranslateStringDesc;
    LPFIND_INTERFACE                   lpFindInterface;
    LPGET_FRAME_NUMBER                 lpGetFrameNumber;
    LPGET_FRAME_LENGTH                 lpGetFrameLength;
    LPTAKE_FRAME_LENGTH_CONTROL        lpTakeFrameLengthControl;
    LPRELEASE_FRAME_LENGTH_CONTROL     lpReleaseFrameLengthControl;
    LPSET_FRAME_LENGTH                 lpSetFrameLength;
    LPGET_DEVICE_INFO                  lpGetDeviceInfo;
    LPISSUE_VENDOR_TRANSFER            lpIssueVendorTransfer;
    LPGET_INTERFACE                    lpGetInterface;
    LPSET_INTERFACE                    lpSetInterface;
    LPGET_DESCRIPTOR                   lpGetDescriptor;
    LPSET_DESCRIPTOR                   lpSetDescriptor;
    LPSET_FEATURE                      lpSetFeature;
    LPCLEAR_FEATURE                    lpClearFeature;
    LPGET_STATUS                       lpGetStatus;
    LPSYNC_FRAME                       lpSyncFrame;
    LPOPEN_PIPE                        lpOpenPipe;
    LPABORT_PIPE_TRANSFERS             lpAbortPipeTransfers;
    LPRESET_PIPE                       lpResetPipe;
    LPCLOSE_PIPE                       lpClosePipe;
    LPIS_PIPE_HALTED                   lpIsPipeHalted;
    LPISSUE_CONTROL_TRANSFER           lpIssueControlTransfer;
    LPISSUE_BULK_TRANSFER              lpIssueBulkTransfer;
    LPISSUE_INTERRUPT_TRANSFER         lpIssueInterruptTransfer;
    LPISSUE_ISOCH_TRANSFER             lpIssueIsochTransfer;
    LPIS_TRANSFER_COMPLETE             lpIsTransferComplete;
    LPGET_TRANSFER_STATUS              lpGetTransferStatus;
    LPGET_ISOCH_RESULTS                lpGetIsochResults;
    LPABORT_TRANSFER                   lpAbortTransfer;
    LPCLOSE_TRANSFER                   lpCloseTransfer;
    LPRESET_DEFAULT_PIPE               lpResetDefaultPipe;
    LPIS_DEFAULT_PIPE_HALTED           lpIsDefaultPipeHalted;
    LPDISABLE_DEVICE                   lpDisableDevice;
    LPSUSPEND_DEVICE                   lpSuspendDevice;
    LPRESUME_DEVICE                    lpResumeDevice;
} CE_USB_FUNCS;
typedef const CE_USB_FUNCS *LPCCE_USB_FUNCS;

#ifdef __cplusplus
}
#endif

#endif /* CE_USB_DDK_H */
