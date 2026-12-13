/*
 * ce_hw_codec.c - Universal WinCE 5.0/6.0/7.0 Hardware Video Decoder Engine (v2.16.0)
 * Author: EVOLZ
 * License: MIT
 *
 * Pure C, zero static imports outside COREDLL:
 *   - Built-in compact [HW-XRAY] hardware diagnostic logger -> zcarlink_boot.log
 *   - Tier 1: Pluggable community / SoC hardware decoder (ce_decoder.dll v2 / v1)
 *   - Tier 2: Universal WinCE DMO Hardware H.264 Decoder (IMediaObject, Category + Root scan)
 *   - Tier 3: Universal WinCE DirectShow Hardware H.264 Filter (IBaseFilter + CLSID_FilterGraph,
 *             supports FORMAT_VideoInfo, FORMAT_VideoInfo2, FORMAT_MPEG2Video)
 *   - Tier 4: Automatic watchdog fallback to built-in ARMv4I Fast-JPEG + Tile-RLE
 */
#include "ce_hw_codec.h"
#include <objbase.h>

extern void ce_boot_log(const char *msg);

#define HW_MAX_CONSECUTIVE_ERRORS 6

#ifndef SPI_GETPLATFORMTYPE
#define SPI_GETPLATFORMTYPE 257
#endif
#ifndef SPI_GETOEMINFO
#define SPI_GETOEMINFO 258
#endif

/* ===================== Dynamic COM / Registry / FS Function Pointers ===================== */
typedef HRESULT (WINAPI *PFN_CoInitializeEx)(LPVOID, DWORD);
typedef void    (WINAPI *PFN_CoUninitialize)(void);
typedef HRESULT (WINAPI *PFN_CoCreateInstance)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID *);
typedef void    (WINAPI *PFN_CoTaskMemFree)(LPVOID);
typedef LONG    (WINAPI *PFN_RegOpenKeyExW)(HKEY, LPCWSTR, DWORD, REGSAM, PHKEY);
typedef LONG    (WINAPI *PFN_RegCloseKey)(HKEY);
typedef LONG    (WINAPI *PFN_RegEnumKeyExW)(HKEY, DWORD, LPWSTR, LPDWORD, LPDWORD, LPWSTR, LPDWORD, PFILETIME);
typedef LONG    (WINAPI *PFN_RegQueryValueExW)(HKEY, LPCWSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
typedef BOOL    (WINAPI *PFN_SystemParametersInfoW)(UINT, UINT, PVOID, UINT);
typedef HANDLE  (WINAPI *PFN_FindFirstFileW)(LPCWSTR, LPWIN32_FIND_DATAW);
typedef BOOL    (WINAPI *PFN_FindNextFileW)(HANDLE, LPWIN32_FIND_DATAW);
typedef BOOL    (WINAPI *PFN_FindClose)(HANDLE);

typedef struct _CE_COM_API {
    HMODULE                   h_ole32;
    HMODULE                   h_core;
    PFN_CoInitializeEx        co_init;
    PFN_CoUninitialize        co_uninit;
    PFN_CoCreateInstance      co_create;
    PFN_CoTaskMemFree         co_free;
    PFN_RegOpenKeyExW         reg_open;
    PFN_RegCloseKey           reg_close;
    PFN_RegEnumKeyExW         reg_enum_k;
    PFN_RegQueryValueExW      reg_query;
    PFN_SystemParametersInfoW spi;
    PFN_FindFirstFileW        find_first;
    PFN_FindNextFileW         find_next;
    PFN_FindClose             find_close;
    int                       com_initialized;
} CE_COM_API;

/* ===================== Verified WinCE GUIDs ===================== */
static const GUID CE_MEDIATYPE_Video =
    { 0x73646976, 0x0000, 0x0010, { 0x80,0x00,0x00,0xAA,0x00,0x38,0x9B,0x71 } };
static const GUID CE_FORMAT_VideoInfo =
    { 0x05589F80, 0xC356, 0x11CE, { 0xBF,0x01,0x00,0xAA,0x00,0x55,0x59,0x5A } };
static const GUID CE_FORMAT_VideoInfo2 =
    { 0xF72A76A0, 0xEB0A, 0x11D0, { 0xAC,0xE4,0x00,0x00,0xC0,0xCC,0x16,0xBA } };
static const GUID CE_FORMAT_MPEG2Video =
    { 0xE06D80E3, 0xDB46, 0x11CF, { 0xB4,0xD1,0x00,0x80,0x5F,0x6C,0xBB,0xEA } };

static const GUID CE_MEDIASUBTYPE_H264 =
    { 0x34363248, 0x0000, 0x0010, { 0x80,0x00,0x00,0xAA,0x00,0x38,0x9B,0x71 } }; /* 'H264' */
static const GUID CE_MEDIASUBTYPE_h264 =
    { 0x34363268, 0x0000, 0x0010, { 0x80,0x00,0x00,0xAA,0x00,0x38,0x9B,0x71 } }; /* 'h264' */
static const GUID CE_MEDIASUBTYPE_AVC1 =
    { 0x31435641, 0x0000, 0x0010, { 0x80,0x00,0x00,0xAA,0x00,0x38,0x9B,0x71 } }; /* 'AVC1' */
static const GUID CE_MEDIASUBTYPE_avc1 =
    { 0x31637661, 0x0000, 0x0010, { 0x80,0x00,0x00,0xAA,0x00,0x38,0x9B,0x71 } }; /* 'avc1' */
static const GUID CE_MEDIASUBTYPE_X264 =
    { 0x34363258, 0x0000, 0x0010, { 0x80,0x00,0x00,0xAA,0x00,0x38,0x9B,0x71 } }; /* 'X264' */

static const GUID CE_MEDIASUBTYPE_RGB565 =
    { 0xE436EB7B, 0x524F, 0x11CE, { 0x9F,0x53,0x00,0x20,0xAF,0x0B,0xA7,0x70 } };
static const GUID CE_MEDIASUBTYPE_RGB24 =
    { 0xE436EB7D, 0x524F, 0x11CE, { 0x9F,0x53,0x00,0x20,0xAF,0x0B,0xA7,0x70 } };
static const GUID CE_MEDIASUBTYPE_RGB32 =
    { 0xE436EB7E, 0x524F, 0x11CE, { 0x9F,0x53,0x00,0x20,0xAF,0x0B,0xA7,0x70 } };
static const GUID CE_MEDIASUBTYPE_YUY2 =
    { 0x32595559, 0x0000, 0x0010, { 0x80,0x00,0x00,0xAA,0x00,0x38,0x9B,0x71 } };
static const GUID CE_MEDIASUBTYPE_NV12 =
    { 0x3231564E, 0x0000, 0x0010, { 0x80,0x00,0x00,0xAA,0x00,0x38,0x9B,0x71 } };
static const GUID CE_MEDIASUBTYPE_YV12 =
    { 0x32315659, 0x0000, 0x0010, { 0x80,0x00,0x00,0xAA,0x00,0x38,0x9B,0x71 } };
static const GUID CE_MEDIASUBTYPE_I420 =
    { 0x30323449, 0x0000, 0x0010, { 0x80,0x00,0x00,0xAA,0x00,0x38,0x9B,0x71 } };
static const GUID CE_MEDIASUBTYPE_IYUV =
    { 0x56555949, 0x0000, 0x0010, { 0x80,0x00,0x00,0xAA,0x00,0x38,0x9B,0x71 } };

static const GUID CE_CLSID_FilterGraph =
    { 0xE436EBB3, 0x524F, 0x11CE, { 0x9F,0x53,0x00,0x20,0xAF,0x0B,0xA7,0x70 } };
static const GUID CE_IID_IFilterGraph =
    { 0x56A8689F, 0x0AD4, 0x11CE, { 0xB0,0x3A,0x00,0x20,0xAF,0x0B,0xA7,0x70 } };
static const GUID CE_IID_IUnknown =
    { 0x00000000, 0x0000, 0x0000, { 0xC0,0x00,0x00,0x00,0x00,0x00,0x00,0x46 } };
static const GUID CE_IID_IMediaObject =
    { 0xD8AD0F58, 0x5494, 0x4102, { 0x97,0xC5,0xEC,0x79,0x8E,0x59,0xBC,0xF4 } };
static const GUID CE_IID_IMediaBuffer =
    { 0x59EFF8B9, 0x938C, 0x4A26, { 0x82,0xF2,0x95,0xCB,0x84,0xCD,0xC8,0x37 } };
static const GUID CE_IID_IBaseFilter =
    { 0x56A86895, 0x0AD4, 0x11CE, { 0xB0,0x3A,0x00,0x20,0xAF,0x0B,0xA7,0x70 } };
static const GUID CE_IID_IPin =
    { 0x56A86891, 0x0AD4, 0x11CE, { 0xB0,0x3A,0x00,0x20,0xAF,0x0B,0xA7,0x70 } };
static const GUID CE_IID_IMemInputPin =
    { 0x56A8689D, 0x0AD4, 0x11CE, { 0xB0,0x3A,0x00,0x20,0xAF,0x0B,0xA7,0x70 } };
static const GUID CE_IID_IMemAllocator =
    { 0x56A8689C, 0x0AD4, 0x11CE, { 0xB0,0x3A,0x00,0x20,0xAF,0x0B,0xA7,0x70 } };
static const GUID CE_IID_IMediaSample =
    { 0x56A8689A, 0x0AD4, 0x11CE, { 0xB0,0x3A,0x00,0x20,0xAF,0x0B,0xA7,0x70 } };

/* ===================== Shared Media Structures (Exact MS ABI) ===================== */
typedef LONGLONG CE_REFTIME;

typedef struct _CE_AM_MEDIA_TYPE {
    GUID      majortype;
    GUID      subtype;
    BOOL      bFixedSizeSamples;
    BOOL      bTemporalCompression;
    ULONG     lSampleSize;
    GUID      formattype;
    IUnknown *pUnk;
    ULONG     cbFormat;
    BYTE     *pbFormat;
} CE_AM_MEDIA_TYPE;

typedef struct _CE_VIDEOINFOHEADER {
    RECT             rcSource;
    RECT             rcTarget;
    DWORD            dwBitRate;
    DWORD            dwBitErrorRate;
    CE_REFTIME       AvgTimePerFrame;
    BITMAPINFOHEADER bmiHeader;
    DWORD            bmiColors[3];
} CE_VIDEOINFOHEADER;

typedef struct _CE_VIDEOINFOHEADER2 {
    RECT             rcSource;
    RECT             rcTarget;
    DWORD            dwBitRate;
    DWORD            dwBitErrorRate;
    CE_REFTIME       AvgTimePerFrame;
    DWORD            dwInterlaceFlags;
    DWORD            dwCopyProtectFlags;
    DWORD            dwPictAspectRatioX;
    DWORD            dwPictAspectRatioY;
    DWORD            dwControlFlags;
    DWORD            dwReserved2;
    BITMAPINFOHEADER bmiHeader;
} CE_VIDEOINFOHEADER2;

typedef struct _CE_MPEG2VIDEOINFO {
    CE_VIDEOINFOHEADER2 hdr;
    DWORD               dwStartTimeCode;
    DWORD               cbSequenceHeader;
    DWORD               dwProfile;
    DWORD               dwLevel;
    DWORD               dwFlags;
    DWORD               dwSequenceHeader[1];
} CE_MPEG2VIDEOINFO;

typedef union _CE_VIDEO_FMT_BUF {
    CE_VIDEOINFOHEADER  vih;
    CE_VIDEOINFOHEADER2 vih2;
    CE_MPEG2VIDEOINFO   m2v;
} CE_VIDEO_FMT_BUF;

/* ===================== Verified DMO COM Interfaces (mediaobj.idl) ===================== */
typedef struct _CE_IMediaBuffer CE_IMediaBuffer;
typedef struct _CE_IMediaBufferVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(CE_IMediaBuffer *, REFIID, void **);
    ULONG   (STDMETHODCALLTYPE *AddRef)(CE_IMediaBuffer *);
    ULONG   (STDMETHODCALLTYPE *Release)(CE_IMediaBuffer *);
    HRESULT (STDMETHODCALLTYPE *SetLength)(CE_IMediaBuffer *, DWORD);
    HRESULT (STDMETHODCALLTYPE *GetMaxLength)(CE_IMediaBuffer *, DWORD *);
    HRESULT (STDMETHODCALLTYPE *GetBufferAndLength)(CE_IMediaBuffer *, BYTE **, DWORD *);
} CE_IMediaBufferVtbl;

struct _CE_IMediaBuffer {
    const CE_IMediaBufferVtbl *lpVtbl;
    LONG     ref_cnt;
    BYTE    *buf;
    DWORD    max_len;
    DWORD    cur_len;
};

typedef struct _CE_DMO_OUTPUT_DATA_BUFFER {
    CE_IMediaBuffer *pBuffer;
    DWORD            dwStatus;
    CE_REFTIME       rtTimestamp;
    CE_REFTIME       rtTimelength;
} CE_DMO_OUTPUT_DATA_BUFFER;

typedef struct _CE_IMediaObject CE_IMediaObject;
typedef struct _CE_IMediaObjectVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(CE_IMediaObject *, REFIID, void **);
    ULONG   (STDMETHODCALLTYPE *AddRef)(CE_IMediaObject *);
    ULONG   (STDMETHODCALLTYPE *Release)(CE_IMediaObject *);
    HRESULT (STDMETHODCALLTYPE *GetStreamCount)(CE_IMediaObject *, DWORD *, DWORD *);
    HRESULT (STDMETHODCALLTYPE *GetInputStreamInfo)(CE_IMediaObject *, DWORD, DWORD *);
    HRESULT (STDMETHODCALLTYPE *GetOutputStreamInfo)(CE_IMediaObject *, DWORD, DWORD *);
    HRESULT (STDMETHODCALLTYPE *GetInputType)(CE_IMediaObject *, DWORD, DWORD, CE_AM_MEDIA_TYPE *);
    HRESULT (STDMETHODCALLTYPE *GetOutputType)(CE_IMediaObject *, DWORD, DWORD, CE_AM_MEDIA_TYPE *);
    HRESULT (STDMETHODCALLTYPE *SetInputType)(CE_IMediaObject *, DWORD, const CE_AM_MEDIA_TYPE *, DWORD);
    HRESULT (STDMETHODCALLTYPE *SetOutputType)(CE_IMediaObject *, DWORD, const CE_AM_MEDIA_TYPE *, DWORD);
    HRESULT (STDMETHODCALLTYPE *GetInputCurrentType)(CE_IMediaObject *, DWORD, CE_AM_MEDIA_TYPE *);
    HRESULT (STDMETHODCALLTYPE *GetOutputCurrentType)(CE_IMediaObject *, DWORD, CE_AM_MEDIA_TYPE *);
    HRESULT (STDMETHODCALLTYPE *GetInputSizeInfo)(CE_IMediaObject *, DWORD, DWORD *, DWORD *, DWORD *);
    HRESULT (STDMETHODCALLTYPE *GetOutputSizeInfo)(CE_IMediaObject *, DWORD, DWORD *, DWORD *);
    HRESULT (STDMETHODCALLTYPE *GetInputMaxLatency)(CE_IMediaObject *, DWORD, CE_REFTIME *);
    HRESULT (STDMETHODCALLTYPE *SetInputMaxLatency)(CE_IMediaObject *, DWORD, CE_REFTIME);
    HRESULT (STDMETHODCALLTYPE *Flush)(CE_IMediaObject *);
    HRESULT (STDMETHODCALLTYPE *Discontinuity)(CE_IMediaObject *, DWORD);
    HRESULT (STDMETHODCALLTYPE *AllocateStreamingResources)(CE_IMediaObject *);
    HRESULT (STDMETHODCALLTYPE *FreeStreamingResources)(CE_IMediaObject *);
    HRESULT (STDMETHODCALLTYPE *GetInputStatus)(CE_IMediaObject *, DWORD, DWORD *);
    HRESULT (STDMETHODCALLTYPE *ProcessInput)(CE_IMediaObject *, DWORD, CE_IMediaBuffer *, DWORD, CE_REFTIME, CE_REFTIME);
    HRESULT (STDMETHODCALLTYPE *ProcessOutput)(CE_IMediaObject *, DWORD, DWORD, CE_DMO_OUTPUT_DATA_BUFFER *, DWORD *);
    HRESULT (STDMETHODCALLTYPE *Lock)(CE_IMediaObject *, LONG);
} CE_IMediaObjectVtbl;
struct _CE_IMediaObject { const CE_IMediaObjectVtbl *lpVtbl; };

/* ===================== Verified DirectShow COM Interfaces (strmif.idl) ===================== */
typedef struct _CE_IPin CE_IPin;
typedef struct _CE_IEnumPins CE_IEnumPins;
typedef struct _CE_IEnumMediaTypes CE_IEnumMediaTypes;
typedef struct _CE_IBaseFilter CE_IBaseFilter;
typedef struct _CE_IFilterGraph CE_IFilterGraph;
typedef struct _CE_IMediaSample CE_IMediaSample;
typedef struct _CE_IMemAllocator CE_IMemAllocator;
typedef struct _CE_IMemInputPin CE_IMemInputPin;

typedef enum _CE_PIN_DIR { CE_PINDIR_INPUT = 0, CE_PINDIR_OUTPUT = 1 } CE_PIN_DIR;

typedef struct _CE_PIN_INFO {
    CE_IBaseFilter *pFilter;
    CE_PIN_DIR      dir;
    WCHAR           achName[128];
} CE_PIN_INFO;

typedef struct _CE_ALLOCATOR_PROPS {
    long cBuffers;
    long cbBuffer;
    long cbAlign;
    long cbPrefix;
} CE_ALLOCATOR_PROPS;

typedef struct _CE_IFilterGraphVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(CE_IFilterGraph *, REFIID, void **);
    ULONG   (STDMETHODCALLTYPE *AddRef)(CE_IFilterGraph *);
    ULONG   (STDMETHODCALLTYPE *Release)(CE_IFilterGraph *);
    HRESULT (STDMETHODCALLTYPE *AddFilter)(CE_IFilterGraph *, CE_IBaseFilter *, LPCWSTR);
    HRESULT (STDMETHODCALLTYPE *RemoveFilter)(CE_IFilterGraph *, CE_IBaseFilter *);
    HRESULT (STDMETHODCALLTYPE *EnumFilters)(CE_IFilterGraph *, void **);
    HRESULT (STDMETHODCALLTYPE *FindFilterByName)(CE_IFilterGraph *, LPCWSTR, CE_IBaseFilter **);
    HRESULT (STDMETHODCALLTYPE *ConnectDirect)(CE_IFilterGraph *, CE_IPin *, CE_IPin *, const CE_AM_MEDIA_TYPE *);
    HRESULT (STDMETHODCALLTYPE *Reconnect)(CE_IFilterGraph *, CE_IPin *);
    HRESULT (STDMETHODCALLTYPE *Disconnect)(CE_IFilterGraph *, CE_IPin *);
    HRESULT (STDMETHODCALLTYPE *SetDefaultSyncSource)(CE_IFilterGraph *);
} CE_IFilterGraphVtbl;
struct _CE_IFilterGraph { const CE_IFilterGraphVtbl *lpVtbl; };

typedef struct _CE_IEnumPinsVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(CE_IEnumPins *, REFIID, void **);
    ULONG   (STDMETHODCALLTYPE *AddRef)(CE_IEnumPins *);
    ULONG   (STDMETHODCALLTYPE *Release)(CE_IEnumPins *);
    HRESULT (STDMETHODCALLTYPE *Next)(CE_IEnumPins *, ULONG, CE_IPin **, ULONG *);
    HRESULT (STDMETHODCALLTYPE *Skip)(CE_IEnumPins *, ULONG);
    HRESULT (STDMETHODCALLTYPE *Reset)(CE_IEnumPins *);
    HRESULT (STDMETHODCALLTYPE *Clone)(CE_IEnumPins *, CE_IEnumPins **);
} CE_IEnumPinsVtbl;
struct _CE_IEnumPins { const CE_IEnumPinsVtbl *lpVtbl; };

typedef struct _CE_IEnumMediaTypesVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(CE_IEnumMediaTypes *, REFIID, void **);
    ULONG   (STDMETHODCALLTYPE *AddRef)(CE_IEnumMediaTypes *);
    ULONG   (STDMETHODCALLTYPE *Release)(CE_IEnumMediaTypes *);
    HRESULT (STDMETHODCALLTYPE *Next)(CE_IEnumMediaTypes *, ULONG, CE_AM_MEDIA_TYPE **, ULONG *);
    HRESULT (STDMETHODCALLTYPE *Skip)(CE_IEnumMediaTypes *, ULONG);
    HRESULT (STDMETHODCALLTYPE *Reset)(CE_IEnumMediaTypes *);
    HRESULT (STDMETHODCALLTYPE *Clone)(CE_IEnumMediaTypes *, CE_IEnumMediaTypes **);
} CE_IEnumMediaTypesVtbl;
struct _CE_IEnumMediaTypes { const CE_IEnumMediaTypesVtbl *lpVtbl; };

typedef struct _CE_IPinVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(CE_IPin *, REFIID, void **);
    ULONG   (STDMETHODCALLTYPE *AddRef)(CE_IPin *);
    ULONG   (STDMETHODCALLTYPE *Release)(CE_IPin *);
    HRESULT (STDMETHODCALLTYPE *Connect)(CE_IPin *, CE_IPin *, const CE_AM_MEDIA_TYPE *);
    HRESULT (STDMETHODCALLTYPE *ReceiveConnection)(CE_IPin *, CE_IPin *, const CE_AM_MEDIA_TYPE *);
    HRESULT (STDMETHODCALLTYPE *Disconnect)(CE_IPin *);
    HRESULT (STDMETHODCALLTYPE *ConnectedTo)(CE_IPin *, CE_IPin **);
    HRESULT (STDMETHODCALLTYPE *ConnectionMediaType)(CE_IPin *, CE_AM_MEDIA_TYPE *);
    HRESULT (STDMETHODCALLTYPE *QueryPinInfo)(CE_IPin *, CE_PIN_INFO *);
    HRESULT (STDMETHODCALLTYPE *QueryDirection)(CE_IPin *, CE_PIN_DIR *);
    HRESULT (STDMETHODCALLTYPE *QueryId)(CE_IPin *, LPWSTR *);
    HRESULT (STDMETHODCALLTYPE *QueryAccept)(CE_IPin *, const CE_AM_MEDIA_TYPE *);
    HRESULT (STDMETHODCALLTYPE *EnumMediaTypes)(CE_IPin *, CE_IEnumMediaTypes **);
    HRESULT (STDMETHODCALLTYPE *QueryInternalConnections)(CE_IPin *, CE_IPin **, ULONG *);
    HRESULT (STDMETHODCALLTYPE *EndOfStream)(CE_IPin *);
    HRESULT (STDMETHODCALLTYPE *BeginFlush)(CE_IPin *);
    HRESULT (STDMETHODCALLTYPE *EndFlush)(CE_IPin *);
    HRESULT (STDMETHODCALLTYPE *NewSegment)(CE_IPin *, CE_REFTIME, CE_REFTIME, double);
} CE_IPinVtbl;
struct _CE_IPin { const CE_IPinVtbl *lpVtbl; };

typedef struct _CE_IBaseFilterVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(CE_IBaseFilter *, REFIID, void **);
    ULONG   (STDMETHODCALLTYPE *AddRef)(CE_IBaseFilter *);
    ULONG   (STDMETHODCALLTYPE *Release)(CE_IBaseFilter *);
    HRESULT (STDMETHODCALLTYPE *GetClassID)(CE_IBaseFilter *, CLSID *);
    HRESULT (STDMETHODCALLTYPE *Stop)(CE_IBaseFilter *);
    HRESULT (STDMETHODCALLTYPE *Pause)(CE_IBaseFilter *);
    HRESULT (STDMETHODCALLTYPE *Run)(CE_IBaseFilter *, CE_REFTIME);
    HRESULT (STDMETHODCALLTYPE *GetState)(CE_IBaseFilter *, DWORD, DWORD *);
    HRESULT (STDMETHODCALLTYPE *SetSyncSource)(CE_IBaseFilter *, IUnknown *);
    HRESULT (STDMETHODCALLTYPE *GetSyncSource)(CE_IBaseFilter *, IUnknown **);
    HRESULT (STDMETHODCALLTYPE *EnumPins)(CE_IBaseFilter *, CE_IEnumPins **);
    HRESULT (STDMETHODCALLTYPE *FindPin)(CE_IBaseFilter *, LPCWSTR, CE_IPin **);
    HRESULT (STDMETHODCALLTYPE *QueryFilterInfo)(CE_IBaseFilter *, void *);
    HRESULT (STDMETHODCALLTYPE *JoinFilterGraph)(CE_IBaseFilter *, IUnknown *, LPCWSTR);
    HRESULT (STDMETHODCALLTYPE *QueryVendorInfo)(CE_IBaseFilter *, LPWSTR *);
} CE_IBaseFilterVtbl;
struct _CE_IBaseFilter { const CE_IBaseFilterVtbl *lpVtbl; };

typedef struct _CE_IMediaSampleVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(CE_IMediaSample *, REFIID, void **);
    ULONG   (STDMETHODCALLTYPE *AddRef)(CE_IMediaSample *);
    ULONG   (STDMETHODCALLTYPE *Release)(CE_IMediaSample *);
    HRESULT (STDMETHODCALLTYPE *GetPointer)(CE_IMediaSample *, BYTE **);
    long    (STDMETHODCALLTYPE *GetSize)(CE_IMediaSample *);
    HRESULT (STDMETHODCALLTYPE *GetTime)(CE_IMediaSample *, CE_REFTIME *, CE_REFTIME *);
    HRESULT (STDMETHODCALLTYPE *SetTime)(CE_IMediaSample *, CE_REFTIME *, CE_REFTIME *);
    HRESULT (STDMETHODCALLTYPE *IsSyncPoint)(CE_IMediaSample *);
    HRESULT (STDMETHODCALLTYPE *SetSyncPoint)(CE_IMediaSample *, BOOL);
    HRESULT (STDMETHODCALLTYPE *IsPreroll)(CE_IMediaSample *);
    HRESULT (STDMETHODCALLTYPE *SetPreroll)(CE_IMediaSample *, BOOL);
    long    (STDMETHODCALLTYPE *GetActualDataLength)(CE_IMediaSample *);
    HRESULT (STDMETHODCALLTYPE *SetActualDataLength)(CE_IMediaSample *, long);
    HRESULT (STDMETHODCALLTYPE *GetMediaType)(CE_IMediaSample *, CE_AM_MEDIA_TYPE **);
    HRESULT (STDMETHODCALLTYPE *SetMediaType)(CE_IMediaSample *, CE_AM_MEDIA_TYPE *);
    HRESULT (STDMETHODCALLTYPE *IsDiscontinuity)(CE_IMediaSample *);
    HRESULT (STDMETHODCALLTYPE *SetDiscontinuity)(CE_IMediaSample *, BOOL);
    HRESULT (STDMETHODCALLTYPE *GetMediaTime)(CE_IMediaSample *, LONGLONG *, LONGLONG *);
    HRESULT (STDMETHODCALLTYPE *SetMediaTime)(CE_IMediaSample *, LONGLONG *, LONGLONG *);
} CE_IMediaSampleVtbl;
struct _CE_IMediaSample { const CE_IMediaSampleVtbl *lpVtbl; };

typedef struct _CE_IMemAllocatorVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(CE_IMemAllocator *, REFIID, void **);
    ULONG   (STDMETHODCALLTYPE *AddRef)(CE_IMemAllocator *);
    ULONG   (STDMETHODCALLTYPE *Release)(CE_IMemAllocator *);
    HRESULT (STDMETHODCALLTYPE *SetProperties)(CE_IMemAllocator *, CE_ALLOCATOR_PROPS *, CE_ALLOCATOR_PROPS *);
    HRESULT (STDMETHODCALLTYPE *GetProperties)(CE_IMemAllocator *, CE_ALLOCATOR_PROPS *);
    HRESULT (STDMETHODCALLTYPE *Commit)(CE_IMemAllocator *);
    HRESULT (STDMETHODCALLTYPE *Decommit)(CE_IMemAllocator *);
    HRESULT (STDMETHODCALLTYPE *GetBuffer)(CE_IMemAllocator *, CE_IMediaSample **, CE_REFTIME *, CE_REFTIME *, DWORD);
    HRESULT (STDMETHODCALLTYPE *ReleaseBuffer)(CE_IMemAllocator *, CE_IMediaSample *);
} CE_IMemAllocatorVtbl;
struct _CE_IMemAllocator { const CE_IMemAllocatorVtbl *lpVtbl; };

typedef struct _CE_IMemInputPinVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(CE_IMemInputPin *, REFIID, void **);
    ULONG   (STDMETHODCALLTYPE *AddRef)(CE_IMemInputPin *);
    ULONG   (STDMETHODCALLTYPE *Release)(CE_IMemInputPin *);
    HRESULT (STDMETHODCALLTYPE *GetAllocator)(CE_IMemInputPin *, CE_IMemAllocator **);
    HRESULT (STDMETHODCALLTYPE *NotifyAllocator)(CE_IMemInputPin *, CE_IMemAllocator *, BOOL);
    HRESULT (STDMETHODCALLTYPE *GetAllocatorRequirements)(CE_IMemInputPin *, CE_ALLOCATOR_PROPS *);
    HRESULT (STDMETHODCALLTYPE *Receive)(CE_IMemInputPin *, CE_IMediaSample *);
    HRESULT (STDMETHODCALLTYPE *ReceiveMultiple)(CE_IMemInputPin *, CE_IMediaSample **, long, long *);
    HRESULT (STDMETHODCALLTYPE *ReceiveCanBlock)(CE_IMemInputPin *);
} CE_IMemInputPinVtbl;
struct _CE_IMemInputPin { const CE_IMemInputPinVtbl *lpVtbl; };

/* ===================== Minimal In-Process DirectShow Sample & Sink ===================== */
typedef struct _CE_SIMPLE_SAMPLE {
    const CE_IMediaSampleVtbl *lpVtbl;
    LONG       ref_cnt;
    BYTE      *buf;
    long       max_len;
    long       actual_len;
    CE_REFTIME t_start;
    CE_REFTIME t_end;
    BOOL       sync_point;
    BOOL       discontinuity;
} CE_SIMPLE_SAMPLE;

typedef struct _CE_SIMPLE_ALLOC {
    const CE_IMemAllocatorVtbl *lpVtbl;
    LONG               ref_cnt;
    CE_ALLOCATOR_PROPS props;
    BYTE              *mem;
    CE_SIMPLE_SAMPLE   sample;
} CE_SIMPLE_ALLOC;

typedef struct _CE_DSHOW_SINK {
    const CE_IPinVtbl         *pin_vtbl;
    const CE_IMemInputPinVtbl *mem_vtbl;
    LONG               ref_cnt;
    CE_IPin           *peer;
    CE_AM_MEDIA_TYPE   mt;
    CE_VIDEOINFOHEADER vih;
    CE_SIMPLE_ALLOC    alloc;
    int                out_pixfmt;
    int                out_w;
    int                out_h;
    int                bottom_up;
    uint16_t          *dst_rgb565;
    int                dst_stride_px;
    int                dst_max_w;
    int                dst_max_h;
    int                got_frame;
    int                decoded_w;
    int                decoded_h;
} CE_DSHOW_SINK;

/* ===================== Main Hardware Codec Context ===================== */
struct _CE_HW_CODEC {
    CE_HW_BACKEND backend;
    int           max_w;
    int           max_h;
    int           consec_errors;
    int           is_flyaudio;
    char          name[80];
    CE_COM_API    com;

    /* Tier 1: ce_decoder.dll plugin */
    HMODULE               h_plugin;
    uint32_t              plugin_caps;
    PFN_CE_HWDEC_OPEN     p_open;
    PFN_CE_HWDEC_DECODE   p_decode;
    PFN_CE_HWDEC_CLOSE    p_close;
    PFN_EXT_DECODE_RGB565 p_v1_decode;
    void                 *plugin_h264_ctx;
    void                 *plugin_mjpeg_ctx;

    /* Tier 2: DMO IMediaObject H.264 */
    CE_IMediaObject  *dmo;
    CE_IMediaBuffer   dmo_in_buf;
    CE_IMediaBuffer   dmo_out_buf;
    BYTE             *dmo_out_mem;
    DWORD             dmo_out_cap;
    int               dmo_pixfmt;
    int               dmo_w;
    int               dmo_h;
    int               dmo_bottom_up;
    CE_REFTIME        dmo_pts;

    /* Tier 3: DirectShow IBaseFilter + FilterGraph H.264 */
    CE_IFilterGraph  *ds_graph;
    CE_IBaseFilter   *ds_filter;
    CE_IPin          *ds_in_pin;
    CE_IMemInputPin  *ds_mem_in;
    CE_IPin          *ds_out_pin;
    CE_SIMPLE_SAMPLE  ds_in_sample;
    CE_DSHOW_SINK     ds_src_pin;
    CE_DSHOW_SINK     ds_sink;
    CE_REFTIME        ds_pts;
};

/* ===================== Utility Helpers ===================== */
static int guid_eq(const GUID *a, const GUID *b) {
    return memcmp(a, b, sizeof(GUID)) == 0;
}

static void w2a_copy(const WCHAR *ws, char *as, int max_chars) {
    int i = 0;
    if (!as || max_chars <= 0) return;
    if (ws) {
        while (ws[i] && i < max_chars - 1) {
            as[i] = (ws[i] < 128) ? (char)ws[i] : '?';
            i++;
        }
    }
    as[i] = '\0';
}

static int hex_val(WCHAR c) {
    if (c >= L'0' && c <= L'9') return (int)(c - L'0');
    if (c >= L'a' && c <= L'f') return 10 + (int)(c - L'a');
    if (c >= L'A' && c <= L'F') return 10 + (int)(c - L'A');
    return -1;
}

static int parse_guid_w(const WCHAR *s, GUID *out) {
    DWORD d1 = 0;
    WORD d2 = 0, d3 = 0;
    BYTE d4[8];
    int i, v;
    if (!s || !out) return 0;
    if (*s == L'{') s++;
    for (i = 0; i < 8; i++) { v = hex_val(*s++); if (v < 0) return 0; d1 = (d1 << 4) | (DWORD)v; }
    if (*s++ != L'-') return 0;
    for (i = 0; i < 4; i++) { v = hex_val(*s++); if (v < 0) return 0; d2 = (WORD)((d2 << 4) | v); }
    if (*s++ != L'-') return 0;
    for (i = 0; i < 4; i++) { v = hex_val(*s++); if (v < 0) return 0; d3 = (WORD)((d3 << 4) | v); }
    if (*s++ != L'-') return 0;
    for (i = 0; i < 2; i++) {
        int h1 = hex_val(*s++), h2 = hex_val(*s++);
        if (h1 < 0 || h2 < 0) return 0;
        d4[i] = (BYTE)((h1 << 4) | h2);
    }
    if (*s++ != L'-') return 0;
    for (i = 2; i < 8; i++) {
        int h1 = hex_val(*s++), h2 = hex_val(*s++);
        if (h1 < 0 || h2 < 0) return 0;
        d4[i] = (BYTE)((h1 << 4) | h2);
    }
    out->Data1 = d1;
    out->Data2 = d2;
    out->Data3 = d3;
    memcpy(out->Data4, d4, 8);
    return 1;
}

static int wstr_has_ci(const WCHAR *hay, const char *needle) {
    int i, j;
    if (!hay || !needle) return 0;
    for (i = 0; hay[i]; i++) {
        for (j = 0; needle[j]; j++) {
            WCHAR c = hay[i + j];
            char a, b;
            if (!c || c >= 128) break;
            a = (char)c;
            if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
            b = needle[j];
            if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
            if (a != b) break;
        }
        if (!needle[j]) return 1;
    }
    return 0;
}

static int is_video_codec_name(const WCHAR *s) {
    static const char *kw[] = {
        "264", "avc", "vpu", "vdec", "mp4", "mpeg", "video", "codec",
        "sirf", "csr", "prima", "atlas", "mtk", "mt33", "tcc", "telechip",
        "cedar", "mfc", "mdp", "vpp", "g2d", "jpg", "jpeg", "omx",
        "media", "ddraw", "quartz", "dshow", "xvid", "divx", "wmv", "hw",
        NULL
    };
    int i;
    if (!s || !s[0]) return 0;
    for (i = 0; kw[i]; i++) {
        if (wstr_has_ci(s, kw[i])) return 1;
    }
    return 0;
}

static int subtype_to_pixfmt(const GUID *sub, int *bpp_out) {
    if (guid_eq(sub, &CE_MEDIASUBTYPE_RGB565)) { if (bpp_out) *bpp_out = 16; return CE_PIXFMT_RGB565; }
    if (guid_eq(sub, &CE_MEDIASUBTYPE_YUY2))   { if (bpp_out) *bpp_out = 16; return CE_PIXFMT_YUY2; }
    if (guid_eq(sub, &CE_MEDIASUBTYPE_NV12))   { if (bpp_out) *bpp_out = 12; return CE_PIXFMT_NV12; }
    if (guid_eq(sub, &CE_MEDIASUBTYPE_YV12))   { if (bpp_out) *bpp_out = 12; return CE_PIXFMT_YV12; }
    if (guid_eq(sub, &CE_MEDIASUBTYPE_I420) ||
        guid_eq(sub, &CE_MEDIASUBTYPE_IYUV))   { if (bpp_out) *bpp_out = 12; return CE_PIXFMT_I420; }
    if (guid_eq(sub, &CE_MEDIASUBTYPE_RGB24))  { if (bpp_out) *bpp_out = 24; return CE_PIXFMT_RGB24; }
    if (guid_eq(sub, &CE_MEDIASUBTYPE_RGB32))  { if (bpp_out) *bpp_out = 32; return CE_PIXFMT_RGB32; }
    return -1;
}

static int pixfmt_priority(int pf) {
    switch (pf) {
    case CE_PIXFMT_RGB565: return 100;
    case CE_PIXFMT_YUY2:   return 85;
    case CE_PIXFMT_NV12:   return 80;
    case CE_PIXFMT_I420:   return 78;
    case CE_PIXFMT_YV12:   return 76;
    case CE_PIXFMT_RGB32:  return 60;
    case CE_PIXFMT_RGB24:  return 50;
    default:               return 0;
    }
}

/* ===================== ARMv4I Zero-Float YUV/RGB -> RGB565 Converter ===================== */
static inline uint8_t clamp_u8(int v) {
    if ((unsigned int)v <= 255U) return (uint8_t)v;
    return (v < 0) ? 0 : 255;
}

static inline uint16_t pack_rgb565(int r, int g, int b) {
    uint8_t cr = clamp_u8(r);
    uint8_t cg = clamp_u8(g);
    uint8_t cb = clamp_u8(b);
    return (uint16_t)(((cr & 0xF8) << 8) | ((cg & 0xFC) << 3) | (cb >> 3));
}

void ce_hw_convert_to_rgb565(const CE_HWDEC_FRAME *src,
                             uint16_t *dst_rgb565,
                             int dst_stride_px,
                             int dst_max_w,
                             int dst_max_h,
                             int *out_w,
                             int *out_h) {
    int w, h, y, x;
    if (!src || !src->plane[0] || !dst_rgb565 || src->width <= 0 || src->height <= 0) return;

    w = (src->width <= dst_max_w) ? src->width : dst_max_w;
    h = (src->height <= dst_max_h) ? src->height : dst_max_h;

    if (src->pixfmt == CE_PIXFMT_RGB565) {
        int st = src->stride[0];
        if (st == 0) st = src->width * 2;
        if (st > 0) {
            for (y = 0; y < h; y++) {
                memcpy(dst_rgb565 + y * dst_stride_px, src->plane[0] + y * st, (size_t)w * 2);
            }
        } else {
            int abs_st = -st;
            for (y = 0; y < h; y++) {
                int sy = src->height - 1 - y;
                memcpy(dst_rgb565 + y * dst_stride_px, src->plane[0] + sy * abs_st, (size_t)w * 2);
            }
        }
    } else if (src->pixfmt == CE_PIXFMT_I420 || src->pixfmt == CE_PIXFMT_YV12) {
        const uint8_t *yp = src->plane[0];
        const uint8_t *up = (src->pixfmt == CE_PIXFMT_I420) ? src->plane[1] : src->plane[2];
        const uint8_t *vp = (src->pixfmt == CE_PIXFMT_I420) ? src->plane[2] : src->plane[1];
        int ys = (src->stride[0] > 0) ? src->stride[0] : src->width;
        int us = (src->stride[1] > 0) ? src->stride[1] : (src->width >> 1);
        int vs = (src->stride[2] > 0) ? src->stride[2] : (src->width >> 1);
        if (!up) up = yp + ys * src->height;
        if (!vp) vp = up + us * (src->height >> 1);

        for (y = 0; y < h; y++) {
            const uint8_t *yr = yp + y * ys;
            const uint8_t *ur = up + (y >> 1) * us;
            const uint8_t *vr = vp + (y >> 1) * vs;
            uint16_t *dr = dst_rgb565 + y * dst_stride_px;
            for (x = 0; x + 1 < w; x += 2) {
                int u = (int)ur[x >> 1] - 128;
                int v = (int)vr[x >> 1] - 128;
                int r_d = (359 * v) >> 8;
                int g_d = (-88 * u - 183 * v) >> 8;
                int b_d = (454 * u) >> 8;
                int y0 = yr[x];
                int y1 = yr[x + 1];
                dr[x]     = pack_rgb565(y0 + r_d, y0 + g_d, y0 + b_d);
                dr[x + 1] = pack_rgb565(y1 + r_d, y1 + g_d, y1 + b_d);
            }
        }
    } else if (src->pixfmt == CE_PIXFMT_NV12) {
        const uint8_t *yp = src->plane[0];
        const uint8_t *uvp = src->plane[1];
        int ys = (src->stride[0] > 0) ? src->stride[0] : src->width;
        int uvs = (src->stride[1] > 0) ? src->stride[1] : src->width;
        if (!uvp) uvp = yp + ys * src->height;

        for (y = 0; y < h; y++) {
            const uint8_t *yr = yp + y * ys;
            const uint8_t *uvr = uvp + (y >> 1) * uvs;
            uint16_t *dr = dst_rgb565 + y * dst_stride_px;
            for (x = 0; x + 1 < w; x += 2) {
                int u = (int)uvr[x] - 128;
                int v = (int)uvr[x + 1] - 128;
                int r_d = (359 * v) >> 8;
                int g_d = (-88 * u - 183 * v) >> 8;
                int b_d = (454 * u) >> 8;
                int y0 = yr[x];
                int y1 = yr[x + 1];
                dr[x]     = pack_rgb565(y0 + r_d, y0 + g_d, y0 + b_d);
                dr[x + 1] = pack_rgb565(y1 + r_d, y1 + g_d, y1 + b_d);
            }
        }
    } else if (src->pixfmt == CE_PIXFMT_YUY2) {
        int st = (src->stride[0] > 0) ? src->stride[0] : (src->width * 2);
        for (y = 0; y < h; y++) {
            const uint8_t *sr = src->plane[0] + y * st;
            uint16_t *dr = dst_rgb565 + y * dst_stride_px;
            for (x = 0; x + 1 < w; x += 2) {
                int y0 = sr[x * 2 + 0];
                int u  = (int)sr[x * 2 + 1] - 128;
                int y1 = sr[x * 2 + 2];
                int v  = (int)sr[x * 2 + 3] - 128;
                int r_d = (359 * v) >> 8;
                int g_d = (-88 * u - 183 * v) >> 8;
                int b_d = (454 * u) >> 8;
                dr[x]     = pack_rgb565(y0 + r_d, y0 + g_d, y0 + b_d);
                dr[x + 1] = pack_rgb565(y1 + r_d, y1 + g_d, y1 + b_d);
            }
        }
    } else if (src->pixfmt == CE_PIXFMT_RGB24 || src->pixfmt == CE_PIXFMT_RGB32) {
        int bpp = (src->pixfmt == CE_PIXFMT_RGB32) ? 4 : 3;
        int st = src->stride[0];
        int flip = 0;
        if (st == 0) st = src->width * bpp;
        if (st < 0) { flip = 1; st = -st; }
        for (y = 0; y < h; y++) {
            int sy = flip ? (src->height - 1 - y) : y;
            const uint8_t *sr = src->plane[0] + sy * st;
            uint16_t *dr = dst_rgb565 + y * dst_stride_px;
            for (x = 0; x < w; x++) {
                uint8_t b = sr[x * bpp + 0];
                uint8_t g = sr[x * bpp + 1];
                uint8_t r = sr[x * bpp + 2];
                dr[x] = (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
            }
        }
    }

    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
}

static void fill_frame_from_linear_buf(CE_HWDEC_FRAME *fr, BYTE *buf, int pixfmt,
                                       int w, int h, int bottom_up) {
    memset(fr, 0, sizeof(*fr));
    fr->width  = w;
    fr->height = h;
    fr->pixfmt = pixfmt;
    fr->plane[0] = buf;
    if (pixfmt == CE_PIXFMT_RGB565) {
        fr->stride[0] = bottom_up ? -(w * 2) : (w * 2);
    } else if (pixfmt == CE_PIXFMT_YUY2) {
        fr->stride[0] = w * 2;
    } else if (pixfmt == CE_PIXFMT_I420 || pixfmt == CE_PIXFMT_YV12) {
        fr->stride[0] = w;
        fr->stride[1] = w >> 1;
        fr->stride[2] = w >> 1;
        fr->plane[1]  = buf + w * h;
        fr->plane[2]  = fr->plane[1] + (w >> 1) * (h >> 1);
    } else if (pixfmt == CE_PIXFMT_NV12) {
        fr->stride[0] = w;
        fr->stride[1] = w;
        fr->plane[1]  = buf + w * h;
    } else if (pixfmt == CE_PIXFMT_RGB24) {
        int st = ((w * 3) + 3) & ~3;
        fr->stride[0] = bottom_up ? -st : st;
    } else if (pixfmt == CE_PIXFMT_RGB32) {
        fr->stride[0] = bottom_up ? -(w * 4) : (w * 4);
    }
}

/* ===================== Dynamic COM & Registry Loader ===================== */
static int com_api_init(CE_COM_API *api) {
    memset(api, 0, sizeof(*api));
    api->h_core = LoadLibraryW(L"coredll.dll");
    if (api->h_core) {
        api->reg_open   = (PFN_RegOpenKeyExW)GetProcAddressW(api->h_core, L"RegOpenKeyExW");
        api->reg_close  = (PFN_RegCloseKey)GetProcAddressW(api->h_core, L"RegCloseKey");
        api->reg_enum_k = (PFN_RegEnumKeyExW)GetProcAddressW(api->h_core, L"RegEnumKeyExW");
        api->reg_query  = (PFN_RegQueryValueExW)GetProcAddressW(api->h_core, L"RegQueryValueExW");
        api->spi        = (PFN_SystemParametersInfoW)GetProcAddressW(api->h_core, L"SystemParametersInfoW");
        api->find_first = (PFN_FindFirstFileW)GetProcAddressW(api->h_core, L"FindFirstFileW");
        api->find_next  = (PFN_FindNextFileW)GetProcAddressW(api->h_core, L"FindNextFileW");
        api->find_close = (PFN_FindClose)GetProcAddressW(api->h_core, L"FindClose");
    }
    api->h_ole32 = LoadLibraryW(L"ole32.dll");
    if (!api->h_ole32) return -1;
    api->co_init   = (PFN_CoInitializeEx)GetProcAddressW(api->h_ole32, L"CoInitializeEx");
    api->co_uninit = (PFN_CoUninitialize)GetProcAddressW(api->h_ole32, L"CoUninitialize");
    api->co_create = (PFN_CoCreateInstance)GetProcAddressW(api->h_ole32, L"CoCreateInstance");
    api->co_free   = (PFN_CoTaskMemFree)GetProcAddressW(api->h_ole32, L"CoTaskMemFree");
    if (!api->co_create) return -1;
    if (api->co_init) {
        HRESULT hr = api->co_init(NULL, COINIT_MULTITHREADED);
        if (SUCCEEDED(hr)) api->com_initialized = 1;
    }
    return 0;
}

static void com_api_free(CE_COM_API *api) {
    if (api->com_initialized && api->co_uninit) {
        api->co_uninit();
        api->com_initialized = 0;
    }
    if (api->h_ole32) { FreeLibrary(api->h_ole32); api->h_ole32 = NULL; }
    if (api->h_core)  { FreeLibrary(api->h_core);  api->h_core = NULL; }
}

static int reg_get_sz(CE_COM_API *com, HKEY hk, const WCHAR *val, WCHAR *buf, DWORD chars) {
    DWORD t = 0, cb = chars * sizeof(WCHAR);
    if (!com->reg_query || !buf || chars == 0) return 0;
    buf[0] = 0;
    if (com->reg_query(hk, val, NULL, &t, (LPBYTE)buf, &cb) == ERROR_SUCCESS &&
        (t == REG_SZ || t == REG_EXPAND_SZ)) {
        buf[chars - 1] = 0;
        return 1;
    }
    return 0;
}

static void free_mt_format(CE_COM_API *com, CE_AM_MEDIA_TYPE *mt) {
    if (!mt) return;
    if (mt->pbFormat && com && com->co_free) {
        com->co_free(mt->pbFormat);
        mt->pbFormat = NULL;
    }
    if (mt->pUnk) {
        mt->pUnk->lpVtbl->Release(mt->pUnk);
        mt->pUnk = NULL;
    }
    mt->cbFormat = 0;
}

/* Built-in Compact [HW-XRAY] Diagnostic Logger + FLYAUDIO Platform Detector */
static int log_hw_xray(CE_COM_API *com) {
    char line[256];
    char p_str[64], o_str[64], d_str[64];
    WCHAR wb[96];
    int fly = 0;

    p_str[0] = o_str[0] = d_str[0] = '\0';
    if (com->spi) {
        wb[0] = 0;
        if (com->spi(SPI_GETPLATFORMTYPE, sizeof(wb), wb, 0)) {
            w2a_copy(wb, p_str, sizeof(p_str));
            if (wstr_has_ci(wb, "flyaudio")) fly = 1;
        }
        wb[0] = 0;
        if (com->spi(SPI_GETOEMINFO, sizeof(wb), wb, 0)) {
            w2a_copy(wb, o_str, sizeof(o_str));
            if (wstr_has_ci(wb, "flyaudio")) fly = 1;
        }
    }
    if (com->reg_open && com->reg_close) {
        HKEY hk = NULL;
        if (com->reg_open(HKEY_LOCAL_MACHINE, L"System\\GDI\\Drivers", 0, 0, &hk) == ERROR_SUCCESS) {
            if (reg_get_sz(com, hk, L"Display", wb, 96) || reg_get_sz(com, hk, L"MainDisplay", wb, 96)) {
                w2a_copy(wb, d_str, sizeof(d_str));
                if (wstr_has_ci(wb, "powervr")) fly = 1;
            }
            com->reg_close(hk);
        }
    }
    sprintf(line, "HW-XRAY Platform=%s | OEM=%s | Display=%s | Profile=%s",
            p_str[0] ? p_str : "-", o_str[0] ? o_str : "-", d_str[0] ? d_str : "-",
            fly ? "FLYAUDIO-PowerVR" : "Universal-WinCE");
    ce_boot_log(line);

    if (fly) return 1; /* FlyAudio profile already mapped; skip slow redundant WinDLL enumeration */

    /* Standard Media DLL check */
    {
        HMODULE h_dd = LoadLibraryW(L"ddraw.dll");
        HMODULE h_qz = LoadLibraryW(L"quartz.dll");
        HMODULE h_im = LoadLibraryW(L"imaging.dll");
        HMODULE h_dm = LoadLibraryW(L"msdmo.dll");
        sprintf(line, "HW-XRAY StdMedia: ole32=%d ddraw=%d quartz=%d imaging=%d msdmo=%d",
                com->h_ole32 ? 1 : 0, h_dd ? 1 : 0, h_qz ? 1 : 0, h_im ? 1 : 0, h_dm ? 1 : 0);
        ce_boot_log(line);
        if (h_dd) FreeLibrary(h_dd);
        if (h_qz) FreeLibrary(h_qz);
        if (h_im) FreeLibrary(h_im);
        if (h_dm) FreeLibrary(h_dm);
    }

    /* Compact Active Drivers dump (all names + DLLs for codec/video/display drivers) */
    if (com->reg_open && com->reg_close && com->reg_enum_k) {
        HKEY hkAct = NULL;
        if (com->reg_open(HKEY_LOCAL_MACHINE, L"Drivers\\Active", 0, 0, &hkAct) == ERROR_SUCCESS) {
            char all_names[220];
            char vid_drvs[220];
            DWORD idx;
            all_names[0] = '\0';
            vid_drvs[0] = '\0';
            for (idx = 0; idx < 128; idx++) {
                WCHAR sub[32], nm[24], key[128], dll[64];
                DWORD sl = 32;
                HKEY hkSub = NULL;
                if (com->reg_enum_k(hkAct, idx, sub, &sl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
                if (com->reg_open(hkAct, sub, 0, 0, &hkSub) == ERROR_SUCCESS) {
                    char na[24], da[64];
                    int has_nm = reg_get_sz(com, hkSub, L"Name", nm, 24);
                    int has_key = reg_get_sz(com, hkSub, L"Key", key, 128);
                    dll[0] = 0;
                    if (has_key) {
                        HKEY hkDrv = NULL;
                        if (com->reg_open(HKEY_LOCAL_MACHINE, key, 0, 0, &hkDrv) == ERROR_SUCCESS) {
                            reg_get_sz(com, hkDrv, L"Dll", dll, 64);
                            com->reg_close(hkDrv);
                        }
                    }
                    if (has_nm) {
                        w2a_copy(nm, na, sizeof(na));
                        if (strlen(all_names) + strlen(na) + 2 < sizeof(all_names)) {
                            if (all_names[0]) strcat(all_names, ",");
                            strcat(all_names, na);
                        }
                        if (is_video_codec_name(nm) || is_video_codec_name(dll) || is_video_codec_name(key)) {
                            char entry[96];
                            w2a_copy(dll, da, sizeof(da));
                            sprintf(entry, "%s(%s)", na, da[0] ? da : "?");
                            if (strlen(vid_drvs) + strlen(entry) + 2 < sizeof(vid_drvs)) {
                                if (vid_drvs[0]) strcat(vid_drvs, ",");
                                strcat(vid_drvs, entry);
                            }
                        }
                    }
                    com->reg_close(hkSub);
                }
            }
            com->reg_close(hkAct);
            sprintf(line, "HW-XRAY ActiveNames: [%s]", all_names);
            ce_boot_log(line);
            if (vid_drvs[0]) {
                sprintf(line, "HW-XRAY VideoDrivers: [%s]", vid_drvs);
                ce_boot_log(line);
            }
        }
    }

    /* Compact \Windows\*.dll hardware codec/SoC scan */
    if (com->find_first && com->find_next && com->find_close) {
        WIN32_FIND_DATAW fd;
        HANDLE hf = com->find_first(L"\\Windows\\*.dll", &fd);
        if (hf != INVALID_HANDLE_VALUE) {
            char chunk[220];
            int count = 0;
            chunk[0] = '\0';
            do {
                if (is_video_codec_name(fd.cFileName)) {
                    char fn[64];
                    w2a_copy(fd.cFileName, fn, sizeof(fn));
                    if (strlen(chunk) + strlen(fn) + 2 >= sizeof(chunk)) {
                        sprintf(line, "HW-XRAY WinDLLs: [%s]", chunk);
                        ce_boot_log(line);
                        chunk[0] = '\0';
                    }
                    if (chunk[0]) strcat(chunk, ",");
                    strcat(chunk, fn);
                    count++;
                }
            } while (com->find_next(hf, &fd) && count < 48);
            com->find_close(hf);
            if (chunk[0]) {
                sprintf(line, "HW-XRAY WinDLLs: [%s]", chunk);
                ce_boot_log(line);
            }
        }
    }
    return fly;
}

/* Build H.264 MediaType in 3 standard variants: 0=VideoInfo, 1=VideoInfo2, 2=MPEG2Video */
static void build_h264_mt_variant(CE_AM_MEDIA_TYPE *mt, CE_VIDEO_FMT_BUF *fb,
                                  int fmt_kind, const GUID *subtype, DWORD fourcc, int w, int h) {
    memset(mt, 0, sizeof(*mt));
    memset(fb, 0, sizeof(*fb));
    mt->majortype = CE_MEDIATYPE_Video;
    mt->subtype   = *subtype;
    mt->bTemporalCompression = TRUE;

    if (fmt_kind == 0) {
        mt->formattype = CE_FORMAT_VideoInfo;
        mt->cbFormat   = sizeof(CE_VIDEOINFOHEADER) - sizeof(fb->vih.bmiColors);
        mt->pbFormat   = (BYTE *)&fb->vih;
        fb->vih.rcSource.right = w; fb->vih.rcSource.bottom = h;
        fb->vih.rcTarget.right = w; fb->vih.rcTarget.bottom = h;
        fb->vih.AvgTimePerFrame = 333333;
        fb->vih.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        fb->vih.bmiHeader.biWidth = w;
        fb->vih.bmiHeader.biHeight = h;
        fb->vih.bmiHeader.biPlanes = 1;
        fb->vih.bmiHeader.biBitCount = 24;
        fb->vih.bmiHeader.biCompression = fourcc;
    } else if (fmt_kind == 1) {
        mt->formattype = CE_FORMAT_VideoInfo2;
        mt->cbFormat   = sizeof(CE_VIDEOINFOHEADER2);
        mt->pbFormat   = (BYTE *)&fb->vih2;
        fb->vih2.rcSource.right = w; fb->vih2.rcSource.bottom = h;
        fb->vih2.rcTarget.right = w; fb->vih2.rcTarget.bottom = h;
        fb->vih2.AvgTimePerFrame = 333333;
        fb->vih2.dwPictAspectRatioX = (DWORD)w;
        fb->vih2.dwPictAspectRatioY = (DWORD)h;
        fb->vih2.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        fb->vih2.bmiHeader.biWidth = w;
        fb->vih2.bmiHeader.biHeight = h;
        fb->vih2.bmiHeader.biPlanes = 1;
        fb->vih2.bmiHeader.biBitCount = 24;
        fb->vih2.bmiHeader.biCompression = fourcc;
    } else {
        mt->formattype = CE_FORMAT_MPEG2Video;
        mt->cbFormat   = sizeof(CE_MPEG2VIDEOINFO);
        mt->pbFormat   = (BYTE *)&fb->m2v;
        fb->m2v.hdr.rcSource.right = w; fb->m2v.hdr.rcSource.bottom = h;
        fb->m2v.hdr.rcTarget.right = w; fb->m2v.hdr.rcTarget.bottom = h;
        fb->m2v.hdr.AvgTimePerFrame = 333333;
        fb->m2v.hdr.dwPictAspectRatioX = (DWORD)w;
        fb->m2v.hdr.dwPictAspectRatioY = (DWORD)h;
        fb->m2v.hdr.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        fb->m2v.hdr.bmiHeader.biWidth = w;
        fb->m2v.hdr.bmiHeader.biHeight = h;
        fb->m2v.hdr.bmiHeader.biPlanes = 1;
        fb->m2v.hdr.bmiHeader.biBitCount = 24;
        fb->m2v.hdr.bmiHeader.biCompression = fourcc;
        fb->m2v.dwProfile = 66; /* Baseline */
        fb->m2v.dwLevel   = 31; /* Level 3.1 */
        fb->m2v.dwFlags   = 4;  /* NAL length size */
    }
}

/* ===================== Minimal IMediaBuffer COM Implementation ===================== */
static HRESULT STDMETHODCALLTYPE mb_qi(CE_IMediaBuffer *This, REFIID riid, void **ppv) {
    if (!ppv) return E_POINTER;
    if (guid_eq(riid, &CE_IID_IUnknown) || guid_eq(riid, &CE_IID_IMediaBuffer)) {
        *ppv = This;
        This->ref_cnt++;
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE mb_addref(CE_IMediaBuffer *This) { return (ULONG)(++This->ref_cnt); }
static ULONG STDMETHODCALLTYPE mb_release(CE_IMediaBuffer *This) {
    if (This->ref_cnt > 1) This->ref_cnt--;
    return (ULONG)This->ref_cnt;
}
static HRESULT STDMETHODCALLTYPE mb_set_len(CE_IMediaBuffer *This, DWORD cb) {
    if (cb > This->max_len) return E_INVALIDARG;
    This->cur_len = cb;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE mb_get_max(CE_IMediaBuffer *This, DWORD *pcb) {
    if (!pcb) return E_POINTER;
    *pcb = This->max_len;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE mb_get_buf(CE_IMediaBuffer *This, BYTE **pp, DWORD *pcb) {
    if (pp) *pp = This->buf;
    if (pcb) *pcb = This->cur_len;
    return S_OK;
}

static const CE_IMediaBufferVtbl g_mb_vtbl = {
    mb_qi, mb_addref, mb_release, mb_set_len, mb_get_max, mb_get_buf
};

/* ===================== Tier 2: Universal WinCE DMO H.264 Probe ===================== */
static int try_open_dmo_clsid(CE_HW_CODEC *hw, const CLSID *clsid, const WCHAR *friendly) {
    CE_IMediaObject *dmo = NULL;
    HRESULT hr = E_FAIL;
    static const struct { const GUID *sub; DWORD fourcc; } in_fmts[] = {
        { &CE_MEDIASUBTYPE_H264, 0x34363248U },
        { &CE_MEDIASUBTYPE_h264, 0x34363268U },
        { &CE_MEDIASUBTYPE_AVC1, 0x31435641U },
        { &CE_MEDIASUBTYPE_avc1, 0x31637661U },
        { &CE_MEDIASUBTYPE_X264, 0x34363258U }
    };
    int i, fk, in_ok = 0;
    int best_pf = -1, best_prio = 0, best_idx = -1;
    DWORD idx;
    char nm[48], log[160];

    w2a_copy(friendly, nm, sizeof(nm));
    hr = hw->com.co_create(clsid, NULL, CLSCTX_INPROC_SERVER, &CE_IID_IMediaObject, (void **)&dmo);
    if (FAILED(hr) || !dmo) return -1;

    for (fk = 0; fk < 3 && !in_ok; fk++) {
        for (i = 0; i < 5; i++) {
            CE_AM_MEDIA_TYPE mt;
            CE_VIDEO_FMT_BUF fb;
            build_h264_mt_variant(&mt, &fb, fk, in_fmts[i].sub, in_fmts[i].fourcc, hw->max_w, hw->max_h);
            hr = dmo->lpVtbl->SetInputType(dmo, 0, &mt, 0);
            if (SUCCEEDED(hr)) { in_ok = 1; break; }
        }
    }
    if (!in_ok) {
        sprintf(log, "HWDEC-TRY DMO '%s': SetInputType(H264) failed hr=0x%08lX", nm[0] ? nm : "?", (unsigned long)hr);
        ce_boot_log(log);
        dmo->lpVtbl->Release(dmo);
        return -1;
    }

    for (idx = 0; idx < 32; idx++) {
        CE_AM_MEDIA_TYPE omt;
        int pf, prio;
        memset(&omt, 0, sizeof(omt));
        hr = dmo->lpVtbl->GetOutputType(dmo, 0, idx, &omt);
        if (FAILED(hr)) break;
        pf = subtype_to_pixfmt(&omt.subtype, NULL);
        prio = pixfmt_priority(pf);
        free_mt_format(&hw->com, &omt);
        if (prio > best_prio) {
            best_prio = prio;
            best_pf = pf;
            best_idx = (int)idx;
        }
    }

    if (best_idx < 0 || best_pf < 0) {
        sprintf(log, "HWDEC-TRY DMO '%s': No RGB565/YUV output type", nm[0] ? nm : "?");
        ce_boot_log(log);
        dmo->lpVtbl->Release(dmo);
        return -1;
    }

    {
        CE_AM_MEDIA_TYPE omt;
        DWORD out_sz = 0, out_align = 0;
        memset(&omt, 0, sizeof(omt));
        hr = dmo->lpVtbl->GetOutputType(dmo, 0, (DWORD)best_idx, &omt);
        if (FAILED(hr)) { dmo->lpVtbl->Release(dmo); return -1; }

        hw->dmo_w = hw->max_w;
        hw->dmo_h = hw->max_h;
        hw->dmo_bottom_up = 0;
        if (omt.pbFormat && omt.cbFormat >= sizeof(CE_VIDEOINFOHEADER) - 12 &&
            guid_eq(&omt.formattype, &CE_FORMAT_VideoInfo)) {
            CE_VIDEOINFOHEADER *ov = (CE_VIDEOINFOHEADER *)omt.pbFormat;
            if (ov->bmiHeader.biWidth > 0) hw->dmo_w = ov->bmiHeader.biWidth;
            if (ov->bmiHeader.biHeight != 0) {
                hw->dmo_h = (ov->bmiHeader.biHeight > 0) ? ov->bmiHeader.biHeight : -ov->bmiHeader.biHeight;
                if (best_pf == CE_PIXFMT_RGB565 || best_pf == CE_PIXFMT_RGB24 || best_pf == CE_PIXFMT_RGB32) {
                    hw->dmo_bottom_up = (ov->bmiHeader.biHeight > 0) ? 1 : 0;
                }
            }
        }
        hr = dmo->lpVtbl->SetOutputType(dmo, 0, &omt, 0);
        free_mt_format(&hw->com, &omt);
        if (FAILED(hr)) {
            sprintf(log, "HWDEC-TRY DMO '%s': SetOutputType failed hr=0x%08lX", nm[0] ? nm : "?", (unsigned long)hr);
            ce_boot_log(log);
            dmo->lpVtbl->Release(dmo);
            return -1;
        }
        dmo->lpVtbl->GetOutputSizeInfo(dmo, 0, &out_sz, &out_align);
        if (out_sz < (DWORD)(hw->dmo_w * hw->dmo_h * 4)) {
            out_sz = (DWORD)(hw->dmo_w * hw->dmo_h * 4);
        }
        hw->dmo_out_mem = (BYTE *)LocalAlloc(LPTR, out_sz);
        if (!hw->dmo_out_mem) { dmo->lpVtbl->Release(dmo); return -1; }
        hw->dmo_out_cap = out_sz;
        dmo->lpVtbl->AllocateStreamingResources(dmo);
    }

    hw->dmo = dmo;
    hw->dmo_pixfmt = best_pf;
    hw->dmo_in_buf.lpVtbl = &g_mb_vtbl;
    hw->dmo_in_buf.ref_cnt = 1;
    hw->dmo_out_buf.lpVtbl = &g_mb_vtbl;
    hw->dmo_out_buf.ref_cnt = 1;
    hw->dmo_out_buf.buf = hw->dmo_out_mem;
    hw->dmo_out_buf.max_len = hw->dmo_out_cap;
    hw->backend = CE_HW_BACKEND_DMO_H264;
    if (nm[0]) sprintf(hw->name, "DMO H.264 (%s)", nm);
    else strcpy(hw->name, "DMO H.264 HW");
    return 0;
}

static int probe_dmo_h264(CE_HW_CODEC *hw) {
    static const WCHAR *dmo_roots[] = {
        L"DirectShow\\MediaObjects\\Categories\\4a69b442-28be-4991-969c-b500adf5d8a8",
        L"DirectShow\\MediaObjects",
        NULL
    };
    int r;
    if (!hw->com.co_create || !hw->com.reg_open || !hw->com.reg_enum_k) return -1;

    for (r = 0; dmo_roots[r]; r++) {
        HKEY hkCat = NULL;
        DWORD idx;
        if (hw->com.reg_open(HKEY_CLASSES_ROOT, dmo_roots[r], 0, 0, &hkCat) != ERROR_SUCCESS) continue;

        for (idx = 0; idx < 64; idx++) {
            WCHAR sub[64];
            DWORD sub_len = 64;
            CLSID clsid;
            if (hw->com.reg_enum_k(hkCat, idx, sub, &sub_len, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
            if (parse_guid_w(sub, &clsid)) {
                WCHAR fname[96], obj_path[128];
                HKEY hkObj = NULL;
                fname[0] = 0;
                wcscpy(obj_path, L"DirectShow\\MediaObjects\\");
                wcsncat(obj_path, sub, 90);
                if (hw->com.reg_open(HKEY_CLASSES_ROOT, obj_path, 0, 0, &hkObj) == ERROR_SUCCESS) {
                    reg_get_sz(&hw->com, hkObj, L"", fname, 96);
                    hw->com.reg_close(hkObj);
                }
                if (r == 1 && fname[0] && !is_video_codec_name(fname)) continue;
                if (try_open_dmo_clsid(hw, &clsid, fname) == 0) {
                    hw->com.reg_close(hkCat);
                    return 0;
                }
            }
        }
        hw->com.reg_close(hkCat);
    }
    return -1;
}

/* ===================== Tier 3: Minimal DirectShow Sample / Allocator / Sink ===================== */
static HRESULT STDMETHODCALLTYPE smp_qi(CE_IMediaSample *T, REFIID r, void **p) {
    if (!p) return E_POINTER;
    if (guid_eq(r, &CE_IID_IUnknown) || guid_eq(r, &CE_IID_IMediaSample)) {
        *p = T; ((CE_SIMPLE_SAMPLE *)T)->ref_cnt++; return S_OK;
    }
    *p = NULL; return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE smp_addref(CE_IMediaSample *T) { return (ULONG)(++((CE_SIMPLE_SAMPLE *)T)->ref_cnt); }
static ULONG STDMETHODCALLTYPE smp_release(CE_IMediaSample *T) {
    CE_SIMPLE_SAMPLE *s = (CE_SIMPLE_SAMPLE *)T;
    if (s->ref_cnt > 1) s->ref_cnt--;
    return (ULONG)s->ref_cnt;
}
static HRESULT STDMETHODCALLTYPE smp_getptr(CE_IMediaSample *T, BYTE **pp) {
    if (!pp) return E_POINTER;
    *pp = ((CE_SIMPLE_SAMPLE *)T)->buf;
    return S_OK;
}
static long STDMETHODCALLTYPE smp_getsize(CE_IMediaSample *T) { return ((CE_SIMPLE_SAMPLE *)T)->max_len; }
static HRESULT STDMETHODCALLTYPE smp_gettime(CE_IMediaSample *T, CE_REFTIME *s, CE_REFTIME *e) {
    CE_SIMPLE_SAMPLE *x = (CE_SIMPLE_SAMPLE *)T;
    if (s) *s = x->t_start;
    if (e) *e = x->t_end;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE smp_settime(CE_IMediaSample *T, CE_REFTIME *s, CE_REFTIME *e) {
    CE_SIMPLE_SAMPLE *x = (CE_SIMPLE_SAMPLE *)T;
    if (s) x->t_start = *s;
    if (e) x->t_end = *e;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE smp_issync(CE_IMediaSample *T) { return ((CE_SIMPLE_SAMPLE *)T)->sync_point ? S_OK : S_FALSE; }
static HRESULT STDMETHODCALLTYPE smp_setsync(CE_IMediaSample *T, BOOL b) { ((CE_SIMPLE_SAMPLE *)T)->sync_point = b; return S_OK; }
static HRESULT STDMETHODCALLTYPE smp_ispreroll(CE_IMediaSample *T) { (void)T; return S_FALSE; }
static HRESULT STDMETHODCALLTYPE smp_setpreroll(CE_IMediaSample *T, BOOL b) { (void)T; (void)b; return S_OK; }
static long STDMETHODCALLTYPE smp_getlen(CE_IMediaSample *T) { return ((CE_SIMPLE_SAMPLE *)T)->actual_len; }
static HRESULT STDMETHODCALLTYPE smp_setlen(CE_IMediaSample *T, long l) { ((CE_SIMPLE_SAMPLE *)T)->actual_len = l; return S_OK; }
static HRESULT STDMETHODCALLTYPE smp_getmt(CE_IMediaSample *T, CE_AM_MEDIA_TYPE **pp) { (void)T; if (pp) *pp = NULL; return S_FALSE; }
static HRESULT STDMETHODCALLTYPE smp_setmt(CE_IMediaSample *T, CE_AM_MEDIA_TYPE *p) { (void)T; (void)p; return S_OK; }
static HRESULT STDMETHODCALLTYPE smp_isdisc(CE_IMediaSample *T) { return ((CE_SIMPLE_SAMPLE *)T)->discontinuity ? S_OK : S_FALSE; }
static HRESULT STDMETHODCALLTYPE smp_setdisc(CE_IMediaSample *T, BOOL b) { ((CE_SIMPLE_SAMPLE *)T)->discontinuity = b; return S_OK; }
static HRESULT STDMETHODCALLTYPE smp_getmtime(CE_IMediaSample *T, LONGLONG *a, LONGLONG *b) { (void)T; (void)a; (void)b; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE smp_setmtime(CE_IMediaSample *T, LONGLONG *a, LONGLONG *b) { (void)T; (void)a; (void)b; return E_NOTIMPL; }

static const CE_IMediaSampleVtbl g_smp_vtbl = {
    smp_qi, smp_addref, smp_release, smp_getptr, smp_getsize, smp_gettime, smp_settime,
    smp_issync, smp_setsync, smp_ispreroll, smp_setpreroll, smp_getlen, smp_setlen,
    smp_getmt, smp_setmt, smp_isdisc, smp_setdisc, smp_getmtime, smp_setmtime
};

static HRESULT STDMETHODCALLTYPE alloc_qi(CE_IMemAllocator *T, REFIID r, void **p) {
    if (!p) return E_POINTER;
    if (guid_eq(r, &CE_IID_IUnknown) || guid_eq(r, &CE_IID_IMemAllocator)) {
        *p = T; ((CE_SIMPLE_ALLOC *)T)->ref_cnt++; return S_OK;
    }
    *p = NULL; return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE alloc_addref(CE_IMemAllocator *T) { return (ULONG)(++((CE_SIMPLE_ALLOC *)T)->ref_cnt); }
static ULONG STDMETHODCALLTYPE alloc_release(CE_IMemAllocator *T) {
    CE_SIMPLE_ALLOC *a = (CE_SIMPLE_ALLOC *)T;
    if (a->ref_cnt > 1) a->ref_cnt--;
    return (ULONG)a->ref_cnt;
}
static HRESULT STDMETHODCALLTYPE alloc_setprops(CE_IMemAllocator *T, CE_ALLOCATOR_PROPS *req, CE_ALLOCATOR_PROPS *act) {
    CE_SIMPLE_ALLOC *a = (CE_SIMPLE_ALLOC *)T;
    if (req) {
        a->props.cBuffers = (req->cBuffers > 0) ? req->cBuffers : 1;
        a->props.cbBuffer = (req->cbBuffer > 0) ? req->cbBuffer : (800 * 480 * 4);
        a->props.cbAlign  = (req->cbAlign > 0) ? req->cbAlign : 16;
        a->props.cbPrefix = 0;
    }
    if (act) *act = a->props;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE alloc_getprops(CE_IMemAllocator *T, CE_ALLOCATOR_PROPS *p) {
    if (!p) return E_POINTER;
    *p = ((CE_SIMPLE_ALLOC *)T)->props;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE alloc_commit(CE_IMemAllocator *T) {
    CE_SIMPLE_ALLOC *a = (CE_SIMPLE_ALLOC *)T;
    if (!a->mem) {
        long sz = (a->props.cbBuffer > 0) ? a->props.cbBuffer : (800 * 480 * 4);
        a->mem = (BYTE *)LocalAlloc(LPTR, (SIZE_T)sz);
        if (!a->mem) return E_OUTOFMEMORY;
        a->sample.lpVtbl = &g_smp_vtbl;
        a->sample.ref_cnt = 1;
        a->sample.buf = a->mem;
        a->sample.max_len = sz;
    }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE alloc_decommit(CE_IMemAllocator *T) {
    CE_SIMPLE_ALLOC *a = (CE_SIMPLE_ALLOC *)T;
    if (a->mem) { LocalFree(a->mem); a->mem = NULL; a->sample.buf = NULL; }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE alloc_getbuf(CE_IMemAllocator *T, CE_IMediaSample **pp, CE_REFTIME *s, CE_REFTIME *e, DWORD f) {
    CE_SIMPLE_ALLOC *a = (CE_SIMPLE_ALLOC *)T;
    (void)s; (void)e; (void)f;
    if (!pp) return E_POINTER;
    if (!a->mem) alloc_commit(T);
    if (!a->mem) return E_OUTOFMEMORY;
    a->sample.ref_cnt++;
    a->sample.actual_len = 0;
    *pp = (CE_IMediaSample *)&a->sample;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE alloc_relbuf(CE_IMemAllocator *T, CE_IMediaSample *s) { (void)T; (void)s; return S_OK; }

static const CE_IMemAllocatorVtbl g_alloc_vtbl = {
    alloc_qi, alloc_addref, alloc_release, alloc_setprops, alloc_getprops,
    alloc_commit, alloc_decommit, alloc_getbuf, alloc_relbuf
};

static CE_DSHOW_SINK *sink_from_mem(CE_IMemInputPin *m) {
    return (CE_DSHOW_SINK *)((BYTE *)m - offsetof(CE_DSHOW_SINK, mem_vtbl));
}
static HRESULT STDMETHODCALLTYPE sink_pin_qi(CE_IPin *T, REFIID r, void **p) {
    CE_DSHOW_SINK *s = (CE_DSHOW_SINK *)T;
    if (!p) return E_POINTER;
    if (guid_eq(r, &CE_IID_IUnknown) || guid_eq(r, &CE_IID_IPin)) {
        *p = &s->pin_vtbl; s->ref_cnt++; return S_OK;
    }
    if (guid_eq(r, &CE_IID_IMemInputPin)) {
        *p = &s->mem_vtbl; s->ref_cnt++; return S_OK;
    }
    *p = NULL; return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE sink_pin_addref(CE_IPin *T) { return (ULONG)(++((CE_DSHOW_SINK *)T)->ref_cnt); }
static ULONG STDMETHODCALLTYPE sink_pin_release(CE_IPin *T) {
    CE_DSHOW_SINK *s = (CE_DSHOW_SINK *)T;
    if (s->ref_cnt > 1) s->ref_cnt--;
    return (ULONG)s->ref_cnt;
}
static HRESULT STDMETHODCALLTYPE sink_pin_connect(CE_IPin *T, CE_IPin *r, const CE_AM_MEDIA_TYPE *mt) { (void)T; (void)r; (void)mt; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE sink_pin_recvconn(CE_IPin *T, CE_IPin *peer, const CE_AM_MEDIA_TYPE *mt) {
    CE_DSHOW_SINK *s = (CE_DSHOW_SINK *)T;
    int pf;
    if (!mt || !guid_eq(&mt->majortype, &CE_MEDIATYPE_Video)) return E_FAIL;
    pf = subtype_to_pixfmt(&mt->subtype, NULL);
    if (pf < 0) return E_FAIL;
    s->out_pixfmt = pf;
    s->peer = peer;
    s->bottom_up = 0;
    if (mt->pbFormat) {
        BITMAPINFOHEADER *bih = NULL;
        if (guid_eq(&mt->formattype, &CE_FORMAT_VideoInfo) && mt->cbFormat >= sizeof(CE_VIDEOINFOHEADER) - 12) {
            bih = &((CE_VIDEOINFOHEADER *)mt->pbFormat)->bmiHeader;
        } else if (guid_eq(&mt->formattype, &CE_FORMAT_VideoInfo2) && mt->cbFormat >= sizeof(CE_VIDEOINFOHEADER2)) {
            bih = &((CE_VIDEOINFOHEADER2 *)mt->pbFormat)->bmiHeader;
        }
        if (bih) {
            if (bih->biWidth > 0) s->out_w = bih->biWidth;
            if (bih->biHeight != 0) {
                s->out_h = (bih->biHeight > 0) ? bih->biHeight : -bih->biHeight;
                if (pf == CE_PIXFMT_RGB565 || pf == CE_PIXFMT_RGB24 || pf == CE_PIXFMT_RGB32) {
                    s->bottom_up = (bih->biHeight > 0) ? 1 : 0;
                }
            }
        }
    }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sink_pin_disconn(CE_IPin *T) { ((CE_DSHOW_SINK *)T)->peer = NULL; return S_OK; }
static HRESULT STDMETHODCALLTYPE sink_pin_connto(CE_IPin *T, CE_IPin **pp) {
    CE_DSHOW_SINK *s = (CE_DSHOW_SINK *)T;
    if (!pp) return E_POINTER;
    *pp = s->peer;
    if (s->peer) s->peer->lpVtbl->AddRef(s->peer);
    return s->peer ? S_OK : E_FAIL;
}
static HRESULT STDMETHODCALLTYPE sink_pin_connmt(CE_IPin *T, CE_AM_MEDIA_TYPE *mt) {
    if (!mt) return E_POINTER;
    *mt = ((CE_DSHOW_SINK *)T)->mt;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sink_pin_qinfo(CE_IPin *T, CE_PIN_INFO *pi) {
    (void)T;
    if (!pi) return E_POINTER;
    memset(pi, 0, sizeof(*pi));
    pi->dir = CE_PINDIR_INPUT;
    wcscpy(pi->achName, L"ZCarlinkSink");
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sink_pin_qdir(CE_IPin *T, CE_PIN_DIR *d) { (void)T; if (d) *d = CE_PINDIR_INPUT; return S_OK; }
static HRESULT STDMETHODCALLTYPE sink_pin_qid(CE_IPin *T, LPWSTR *id) { (void)T; if (id) *id = NULL; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE sink_pin_qacc(CE_IPin *T, const CE_AM_MEDIA_TYPE *mt) {
    (void)T;
    if (!mt || !guid_eq(&mt->majortype, &CE_MEDIATYPE_Video)) return S_FALSE;
    return (subtype_to_pixfmt(&mt->subtype, NULL) >= 0) ? S_OK : S_FALSE;
}
static HRESULT STDMETHODCALLTYPE sink_pin_enummt(CE_IPin *T, CE_IEnumMediaTypes **pp) { (void)T; if (pp) *pp = NULL; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE sink_pin_qic(CE_IPin *T, CE_IPin **a, ULONG *b) { (void)T; (void)a; (void)b; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE sink_pin_eos(CE_IPin *T) { (void)T; return S_OK; }
static HRESULT STDMETHODCALLTYPE sink_pin_bf(CE_IPin *T) { (void)T; return S_OK; }
static HRESULT STDMETHODCALLTYPE sink_pin_ef(CE_IPin *T) { (void)T; return S_OK; }
static HRESULT STDMETHODCALLTYPE sink_pin_newseg(CE_IPin *T, CE_REFTIME a, CE_REFTIME b, double c) { (void)T; (void)a; (void)b; (void)c; return S_OK; }

static const CE_IPinVtbl g_sink_pin_vtbl = {
    sink_pin_qi, sink_pin_addref, sink_pin_release, sink_pin_connect, sink_pin_recvconn,
    sink_pin_disconn, sink_pin_connto, sink_pin_connmt, sink_pin_qinfo, sink_pin_qdir,
    sink_pin_qid, sink_pin_qacc, sink_pin_enummt, sink_pin_qic, sink_pin_eos,
    sink_pin_bf, sink_pin_ef, sink_pin_newseg
};

static HRESULT STDMETHODCALLTYPE mem_qi(CE_IMemInputPin *M, REFIID r, void **p) {
    return sink_pin_qi((CE_IPin *)sink_from_mem(M), r, p);
}
static ULONG STDMETHODCALLTYPE mem_addref(CE_IMemInputPin *M) { return sink_pin_addref((CE_IPin *)sink_from_mem(M)); }
static ULONG STDMETHODCALLTYPE mem_release(CE_IMemInputPin *M) { return sink_pin_release((CE_IPin *)sink_from_mem(M)); }
static HRESULT STDMETHODCALLTYPE mem_getalloc(CE_IMemInputPin *M, CE_IMemAllocator **pp) {
    CE_DSHOW_SINK *s = sink_from_mem(M);
    if (!pp) return E_POINTER;
    s->alloc.ref_cnt++;
    *pp = (CE_IMemAllocator *)&s->alloc;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE mem_notifyalloc(CE_IMemInputPin *M, CE_IMemAllocator *a, BOOL ro) { (void)M; (void)a; (void)ro; return S_OK; }
static HRESULT STDMETHODCALLTYPE mem_getreq(CE_IMemInputPin *M, CE_ALLOCATOR_PROPS *p) { (void)M; (void)p; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE mem_receive(CE_IMemInputPin *M, CE_IMediaSample *smp) {
    CE_DSHOW_SINK *s = sink_from_mem(M);
    BYTE *ptr = NULL;
    long len;
    if (!smp || !s->dst_rgb565) return S_OK;
    len = smp->lpVtbl->GetActualDataLength(smp);
    if (len <= 0 || FAILED(smp->lpVtbl->GetPointer(smp, &ptr)) || !ptr) return S_OK;
    {
        CE_HWDEC_FRAME fr;
        fill_frame_from_linear_buf(&fr, ptr, s->out_pixfmt, s->out_w, s->out_h, s->bottom_up);
        ce_hw_convert_to_rgb565(&fr, s->dst_rgb565, s->dst_stride_px,
                                s->dst_max_w, s->dst_max_h, &s->decoded_w, &s->decoded_h);
        s->got_frame = 1;
    }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE mem_recvmul(CE_IMemInputPin *M, CE_IMediaSample **arr, long n, long *done) {
    long i;
    for (i = 0; i < n; i++) mem_receive(M, arr[i]);
    if (done) *done = n;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE mem_canblock(CE_IMemInputPin *M) { (void)M; return S_FALSE; }

static const CE_IMemInputPinVtbl g_sink_mem_vtbl = {
    mem_qi, mem_addref, mem_release, mem_getalloc, mem_notifyalloc,
    mem_getreq, mem_receive, mem_recvmul, mem_canblock
};

static int try_open_dshow_filter(CE_HW_CODEC *hw, const CLSID *clsid,
                                 const WCHAR *friendly, const WCHAR *dll_name) {
    CE_IFilterGraph *graph = NULL;
    CE_IBaseFilter *flt = NULL;
    CE_IEnumPins *ep = NULL;
    CE_IPin *in_pin = NULL, *out_pin = NULL;
    CE_IMemInputPin *mem_in = NULL;
    HRESULT hr = E_FAIL;
    static const struct { const GUID *sub; DWORD fourcc; } in_fmts[] = {
        { &CE_MEDIASUBTYPE_H264, 0x34363248U },
        { &CE_MEDIASUBTYPE_h264, 0x34363268U },
        { &CE_MEDIASUBTYPE_AVC1, 0x31435641U },
        { &CE_MEDIASUBTYPE_avc1, 0x31637661U },
        { &CE_MEDIASUBTYPE_X264, 0x34363258U }
    };
    int i, fk, conn_in = 0, conn_out = 0;
    const char *fail_step = "CoCreate";
    char nm[48], dn[48], log[180];

    w2a_copy(friendly, nm, sizeof(nm));
    w2a_copy(dll_name, dn, sizeof(dn));

    hr = hw->com.co_create(clsid, NULL, CLSCTX_INPROC_SERVER, &CE_IID_IBaseFilter, (void **)&flt);
    if (FAILED(hr) || !flt) goto fail_log;

    /* Create real FilterGraph so OEM VPU filters that require m_pGraph != NULL succeed */
    if (SUCCEEDED(hw->com.co_create(&CE_CLSID_FilterGraph, NULL, CLSCTX_INPROC_SERVER,
                                    &CE_IID_IFilterGraph, (void **)&graph)) && graph) {
        graph->lpVtbl->AddFilter(graph, flt, L"ZCarlinkHW");
    }

    fail_step = "EnumPins";
    hr = flt->lpVtbl->EnumPins(flt, &ep);
    if (FAILED(hr) || !ep) goto fail_log;

    while (1) {
        CE_IPin *p = NULL;
        ULONG got = 0;
        if (ep->lpVtbl->Next(ep, 1, &p, &got) != S_OK || got == 0 || !p) break;
        {
            CE_PIN_DIR dir = CE_PINDIR_INPUT;
            p->lpVtbl->QueryDirection(p, &dir);
            if (dir == CE_PINDIR_INPUT && !in_pin) in_pin = p;
            else if (dir == CE_PINDIR_OUTPUT && !out_pin) out_pin = p;
            else p->lpVtbl->Release(p);
        }
    }
    ep->lpVtbl->Release(ep);

    fail_step = "NoPins";
    if (!in_pin || !out_pin) goto fail_log;
    fail_step = "QI_MemInputPin";
    hr = in_pin->lpVtbl->QueryInterface(in_pin, &CE_IID_IMemInputPin, (void **)&mem_in);
    if (FAILED(hr) || !mem_in) goto fail_log;

    memset(&hw->ds_src_pin, 0, sizeof(hw->ds_src_pin));
    hw->ds_src_pin.pin_vtbl = &g_sink_pin_vtbl;
    hw->ds_src_pin.ref_cnt  = 1;

    memset(&hw->ds_sink, 0, sizeof(hw->ds_sink));
    hw->ds_sink.pin_vtbl = &g_sink_pin_vtbl;
    hw->ds_sink.mem_vtbl = &g_sink_mem_vtbl;
    hw->ds_sink.ref_cnt  = 1;
    hw->ds_sink.out_pixfmt = -1;
    hw->ds_sink.out_w    = hw->max_w;
    hw->ds_sink.out_h    = hw->max_h;
    hw->ds_sink.alloc.lpVtbl = &g_alloc_vtbl;
    hw->ds_sink.alloc.ref_cnt = 1;
    hw->ds_sink.alloc.props.cBuffers = 1;
    hw->ds_sink.alloc.props.cbBuffer = hw->max_w * hw->max_h * 4;
    hw->ds_sink.alloc.props.cbAlign  = 16;

    fail_step = "RecvConnIn(H264)";
    for (fk = 0; fk < 3 && !conn_in; fk++) {
        for (i = 0; i < 5; i++) {
            CE_AM_MEDIA_TYPE mt;
            CE_VIDEO_FMT_BUF fb;
            build_h264_mt_variant(&mt, &fb, fk, in_fmts[i].sub, in_fmts[i].fourcc, hw->max_w, hw->max_h);
            hr = in_pin->lpVtbl->ReceiveConnection(in_pin, (CE_IPin *)&hw->ds_src_pin, &mt);
            if (SUCCEEDED(hr)) { conn_in = 1; break; }
        }
    }
    if (!conn_in) goto fail_log;

    fail_step = "ConnectOut";
    hr = out_pin->lpVtbl->Connect(out_pin, (CE_IPin *)&hw->ds_sink, NULL);
    if (SUCCEEDED(hr)) conn_out = 1;
    if (!conn_out || hw->ds_sink.out_pixfmt < 0) goto fail_log;

    hw->ds_sink.alloc.lpVtbl->Commit((CE_IMemAllocator *)&hw->ds_sink.alloc);
    fail_step = "Run";
    hr = flt->lpVtbl->Run(flt, 0);
    if (FAILED(hr)) goto fail_log;

    hw->ds_graph  = graph;
    hw->ds_filter = flt;
    hw->ds_in_pin = in_pin;
    hw->ds_mem_in = mem_in;
    hw->ds_out_pin = out_pin;
    hw->ds_in_sample.lpVtbl = &g_smp_vtbl;
    hw->ds_in_sample.ref_cnt = 1;
    hw->backend = CE_HW_BACKEND_DSHOW_H264;
    if (nm[0]) sprintf(hw->name, "DShow H.264 (%s)", nm);
    else if (dn[0]) sprintf(hw->name, "DShow H.264 (%s)", dn);
    else strcpy(hw->name, "DShow H.264 HW");
    return 0;

fail_log:
    sprintf(log, "HWDEC-TRY DShow '%s' (%s): %s failed hr=0x%08lX",
            nm[0] ? nm : "?", dn[0] ? dn : "?", fail_step, (unsigned long)hr);
    ce_boot_log(log);
    if (conn_out && out_pin) out_pin->lpVtbl->Disconnect(out_pin);
    if (conn_in && in_pin) in_pin->lpVtbl->Disconnect(in_pin);
    if (hw->ds_sink.alloc.mem) { LocalFree(hw->ds_sink.alloc.mem); hw->ds_sink.alloc.mem = NULL; }
    if (mem_in) mem_in->lpVtbl->Release(mem_in);
    if (in_pin) in_pin->lpVtbl->Release(in_pin);
    if (out_pin) out_pin->lpVtbl->Release(out_pin);
    if (graph && flt) graph->lpVtbl->RemoveFilter(graph, flt);
    if (flt) flt->lpVtbl->Release(flt);
    if (graph) graph->lpVtbl->Release(graph);
    return -1;
}

static void lookup_clsid_meta(CE_COM_API *com, const WCHAR *clsid_str,
                              WCHAR *out_name, DWORD name_ch,
                              WCHAR *out_dll, DWORD dll_ch) {
    WCHAR path[128];
    HKEY hk = NULL;
    if (out_name && name_ch) out_name[0] = 0;
    if (out_dll && dll_ch) out_dll[0] = 0;
    if (!com->reg_open || !com->reg_close) return;

    wcscpy(path, L"CLSID\\");
    wcsncat(path, clsid_str, 80);
    if (com->reg_open(HKEY_CLASSES_ROOT, path, 0, 0, &hk) == ERROR_SUCCESS) {
        if (out_name && name_ch) reg_get_sz(com, hk, L"", out_name, name_ch);
        {
            HKEY hkIn = NULL;
            if (com->reg_open(hk, L"InprocServer32", 0, 0, &hkIn) == ERROR_SUCCESS) {
                if (out_dll && dll_ch) reg_get_sz(com, hkIn, L"", out_dll, dll_ch);
                com->reg_close(hkIn);
            }
        }
        com->reg_close(hk);
    }
}

static int probe_dshow_h264(CE_HW_CODEC *hw) {
    static const WCHAR *reg_roots[] = {
        L"CLSID\\{083863F1-70DE-11D0-BD40-00A0C911CE86}\\Instance",
        L"Filter",
        NULL
    };
    int r, found_any = 0;
    if (!hw->com.co_create || !hw->com.reg_open || !hw->com.reg_enum_k || !hw->com.reg_query) return -1;

    for (r = 0; reg_roots[r]; r++) {
        HKEY hk = NULL;
        DWORD idx;
        if (hw->com.reg_open(HKEY_CLASSES_ROOT, reg_roots[r], 0, 0, &hk) != ERROR_SUCCESS) continue;
        for (idx = 0; idx < 128; idx++) {
            WCHAR sub[80], fname[128], clsid_str[80], clsid_name[96], dll_name[96];
            DWORD sub_len = 80;
            HKEY hkSub = NULL;
            CLSID clsid;
            if (hw->com.reg_enum_k(hk, idx, sub, &sub_len, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
            fname[0] = 0;
            clsid_str[0] = 0;
            if (hw->com.reg_open(hk, sub, 0, 0, &hkSub) == ERROR_SUCCESS) {
                if (!reg_get_sz(&hw->com, hkSub, L"FriendlyName", fname, 128)) {
                    reg_get_sz(&hw->com, hkSub, L"", fname, 128);
                }
                if (!reg_get_sz(&hw->com, hkSub, L"CLSID", clsid_str, 80)) {
                    wcsncpy(clsid_str, sub, 79);
                    clsid_str[79] = 0;
                }
                hw->com.reg_close(hkSub);
            } else {
                wcsncpy(clsid_str, sub, 79);
                clsid_str[79] = 0;
            }
            lookup_clsid_meta(&hw->com, clsid_str, clsid_name, 96, dll_name, 96);
            if (!fname[0] && clsid_name[0]) wcsncpy(fname, clsid_name, 127);

            /* Skip known non-H.264 built-in quartz.dll / audio / playlist / parser filters for instant boot */
            if (wstr_has_ci(fname, "audio") || wstr_has_ci(fname, "mp3") ||
                wstr_has_ci(fname, "aac") || wstr_has_ci(fname, "renderer") ||
                wstr_has_ci(fname, "splitter") || wstr_has_ci(fname, "source") ||
                wstr_has_ci(fname, "mux") || wstr_has_ci(fname, "playlist") ||
                wstr_has_ci(fname, "parser") || wstr_has_ci(fname, "handler") ||
                wstr_has_ci(fname, "wrapper") || wstr_has_ci(fname, "layer-3") ||
                wstr_has_ci(fname, "overlay mixer") || wstr_has_ci(fname, "avi decompressor") ||
                wstr_has_ci(fname, "multi-file") || wstr_has_ci(fname, "file-rendering")) {
                continue;
            }
            if (!(is_video_codec_name(fname) || is_video_codec_name(dll_name))) {
                continue;
            }
            if (parse_guid_w(clsid_str, &clsid)) {
                found_any++;
                if (try_open_dshow_filter(hw, &clsid, fname, dll_name) == 0) {
                    hw->com.reg_close(hk);
                    return 0;
                }
            }
        }
        hw->com.reg_close(hk);
    }
    if (found_any == 0) {
        ce_boot_log("HWDEC-TRY DShow: 0 candidate video decoder filters in HKCR\\Filter / LegacyCategory");
    }
    return -1;
}

/* ===================== Tier 1: Pluggable ce_decoder.dll Probe ===================== */
static int probe_plugin_dll(CE_HW_CODEC *hw) {
    HMODULE h = LoadLibraryW(L"ce_decoder.dll");
    PFN_CE_HWDEC_QUERY p_query;
    PFN_CE_HWDEC_NAME  p_name;
    if (!h) return -1;

    p_query     = (PFN_CE_HWDEC_QUERY)GetProcAddressW(h, L"ce_hwdec_query");
    p_name      = (PFN_CE_HWDEC_NAME)GetProcAddressW(h, L"ce_hwdec_name");
    hw->p_open  = (PFN_CE_HWDEC_OPEN)GetProcAddressW(h, L"ce_hwdec_open");
    hw->p_decode = (PFN_CE_HWDEC_DECODE)GetProcAddressW(h, L"ce_hwdec_decode");
    hw->p_close = (PFN_CE_HWDEC_CLOSE)GetProcAddressW(h, L"ce_hwdec_close");

    if (hw->p_open && hw->p_decode && hw->p_close) {
        hw->plugin_caps = p_query ? p_query() : (CE_HWDEC_CAP_H264 | CE_HWDEC_CAP_MJPEG);
        if (hw->plugin_caps & CE_HWDEC_CAP_H264) {
            hw->plugin_h264_ctx = hw->p_open(CE_CODEC_H264, hw->max_w, hw->max_h);
        }
        if (hw->plugin_caps & CE_HWDEC_CAP_MJPEG) {
            hw->plugin_mjpeg_ctx = hw->p_open(CE_CODEC_MJPEG, hw->max_w, hw->max_h);
        }
        if (hw->plugin_h264_ctx || hw->plugin_mjpeg_ctx) {
            const char *nm = p_name ? p_name() : "ce_decoder.dll";
            hw->h_plugin = h;
            hw->backend = CE_HW_BACKEND_PLUGIN_V2;
            sprintf(hw->name, "Plugin: %.64s", nm ? nm : "ce_decoder.dll");
            return 0;
        }
    }

    hw->p_v1_decode = (PFN_EXT_DECODE_RGB565)GetProcAddressW(h, L"ce_ext_decode_rgb565");
    if (hw->p_v1_decode) {
        hw->h_plugin = h;
        hw->plugin_caps = CE_HWDEC_CAP_H264 | CE_HWDEC_CAP_MJPEG;
        hw->backend = CE_HW_BACKEND_PLUGIN_V1;
        strcpy(hw->name, "Plugin: ce_decoder.dll (v1)");
        return 0;
    }

    FreeLibrary(h);
    return -1;
}

/* ===================== Public Lifecycle & Decode API ===================== */
CE_HW_CODEC *ce_hw_codec_create(int enable_hw, int max_w, int max_h) {
    CE_HW_CODEC *hw = (CE_HW_CODEC *)LocalAlloc(LPTR, sizeof(CE_HW_CODEC));
    if (!hw) return NULL;
    hw->max_w = (max_w > 0) ? max_w : 800;
    hw->max_h = (max_h > 0) ? max_h : 480;
    hw->backend = CE_HW_BACKEND_NONE;
    strcpy(hw->name, enable_hw ? "SW ARMv4I (No HW H.264)" : "SW ARMv4I (HW Disabled)");

    if (!enable_hw) {
        ce_boot_log("HWDEC: Disabled by config (using SW ARMv4I JPEG+TileRLE)");
        return hw;
    }

    /* Tier 1: Community / SoC Plugin ce_decoder.dll */
    if (probe_plugin_dll(hw) == 0) {
        char log[128];
        sprintf(log, "HWDEC: Active Tier-1 -> %s", hw->name);
        ce_boot_log(log);
        return hw;
    }

    /* Init COM + detect platform (FLYAUDIO PowerVR vs Universal WinCE) */
    {
        int com_ok = (com_api_init(&hw->com) == 0);
        hw->is_flyaudio = log_hw_xray(&hw->com);
        if (hw->is_flyaudio) {
            /* FlyAudio SiRF Prima ROM has no H.264 DMO/DShow filter (only WMV/MPEG4);
             * skip slow DMO/DShow scan and use native 16-bit ddi_powervr.dll 2D BitBlt + ARMv4I Fast-JPEG/TileRLE */
            strcpy(hw->name, "FLYAUDIO DDI-2D + FastJPEG");
            ce_boot_log("HWDEC: FLYAUDIO profile -> DDI 2D RGB565 fast path + ARMv4I Fast-JPEG/TileRLE");
            return hw;
        }
        if (com_ok) {
            if (probe_dmo_h264(hw) == 0) {
                char log[128];
                sprintf(log, "HWDEC: Active Tier-2 -> %s", hw->name);
                ce_boot_log(log);
                return hw;
            }
            if (probe_dshow_h264(hw) == 0) {
                char log[128];
                sprintf(log, "HWDEC: Active Tier-3 -> %s", hw->name);
                ce_boot_log(log);
                return hw;
            }
        }
    }

    ce_boot_log("HWDEC: No WinCE H.264 DMO/DShow/Plugin found -> SW ARMv4I JPEG+TileRLE");
    return hw;
}

void ce_hw_codec_destroy(CE_HW_CODEC *hw) {
    if (!hw) return;

    if (hw->ds_filter) {
        hw->ds_filter->lpVtbl->Stop(hw->ds_filter);
        if (hw->ds_out_pin) hw->ds_out_pin->lpVtbl->Disconnect(hw->ds_out_pin);
        if (hw->ds_in_pin)  hw->ds_in_pin->lpVtbl->Disconnect(hw->ds_in_pin);
        if (hw->ds_mem_in)  hw->ds_mem_in->lpVtbl->Release(hw->ds_mem_in);
        if (hw->ds_in_pin)  hw->ds_in_pin->lpVtbl->Release(hw->ds_in_pin);
        if (hw->ds_out_pin) hw->ds_out_pin->lpVtbl->Release(hw->ds_out_pin);
        if (hw->ds_graph)   hw->ds_graph->lpVtbl->RemoveFilter(hw->ds_graph, hw->ds_filter);
        hw->ds_filter->lpVtbl->Release(hw->ds_filter);
        hw->ds_filter = NULL;
    }
    if (hw->ds_graph) {
        hw->ds_graph->lpVtbl->Release(hw->ds_graph);
        hw->ds_graph = NULL;
    }
    if (hw->ds_sink.alloc.mem) {
        LocalFree(hw->ds_sink.alloc.mem);
        hw->ds_sink.alloc.mem = NULL;
    }

    if (hw->dmo) {
        hw->dmo->lpVtbl->FreeStreamingResources(hw->dmo);
        hw->dmo->lpVtbl->Release(hw->dmo);
        hw->dmo = NULL;
    }
    if (hw->dmo_out_mem) {
        LocalFree(hw->dmo_out_mem);
        hw->dmo_out_mem = NULL;
    }

    if (hw->p_close) {
        if (hw->plugin_h264_ctx)  { hw->p_close(hw->plugin_h264_ctx);  hw->plugin_h264_ctx = NULL; }
        if (hw->plugin_mjpeg_ctx) { hw->p_close(hw->plugin_mjpeg_ctx); hw->plugin_mjpeg_ctx = NULL; }
    }
    if (hw->h_plugin) {
        FreeLibrary(hw->h_plugin);
        hw->h_plugin = NULL;
    }

    com_api_free(&hw->com);
    LocalFree(hw);
}

int ce_hw_codec_has_h264(const CE_HW_CODEC *hw) {
    if (!hw || hw->consec_errors >= HW_MAX_CONSECUTIVE_ERRORS) return 0;
    if (hw->backend == CE_HW_BACKEND_DMO_H264 || hw->backend == CE_HW_BACKEND_DSHOW_H264) return 1;
    if (hw->backend == CE_HW_BACKEND_PLUGIN_V2 && hw->plugin_h264_ctx) return 1;
    if (hw->backend == CE_HW_BACKEND_PLUGIN_V1 && hw->p_v1_decode) return 1;
    return 0;
}

int ce_hw_codec_has_mjpeg(const CE_HW_CODEC *hw) {
    if (!hw || hw->consec_errors >= HW_MAX_CONSECUTIVE_ERRORS) return 0;
    if (hw->backend == CE_HW_BACKEND_PLUGIN_V2 && hw->plugin_mjpeg_ctx) return 1;
    if (hw->backend == CE_HW_BACKEND_PLUGIN_V1 && hw->p_v1_decode) return 1;
    return 0;
}

int ce_hw_codec_is_flyaudio(const CE_HW_CODEC *hw) {
    return (hw && hw->is_flyaudio) ? 1 : 0;
}

CE_HW_BACKEND ce_hw_codec_get_backend(const CE_HW_CODEC *hw) {
    return hw ? hw->backend : CE_HW_BACKEND_NONE;
}

const char *ce_hw_codec_get_name(const CE_HW_CODEC *hw) {
    return hw ? hw->name : "SW ARMv4I";
}

int ce_hw_codec_decode_rgb565(CE_HW_CODEC *hw,
                              uint8_t codec_type,
                              const uint8_t *in_data,
                              uint32_t in_len,
                              uint16_t *dst_rgb565,
                              int dst_stride_px,
                              int dst_max_w,
                              int dst_max_h,
                              int *out_w,
                              int *out_h) {
    if (!hw || !in_data || in_len == 0 || !dst_rgb565) return -1;
    if (hw->consec_errors >= HW_MAX_CONSECUTIVE_ERRORS) return -1;

    if (hw->backend == CE_HW_BACKEND_PLUGIN_V2) {
        void *ctx = (codec_type == CE_CODEC_H264) ? hw->plugin_h264_ctx : hw->plugin_mjpeg_ctx;
        CE_HWDEC_FRAME fr;
        if (!ctx || !hw->p_decode) return -1;
        memset(&fr, 0, sizeof(fr));
        if (hw->p_decode(ctx, in_data, in_len, &fr) == 0 && fr.plane[0]) {
            ce_hw_convert_to_rgb565(&fr, dst_rgb565, dst_stride_px, dst_max_w, dst_max_h, out_w, out_h);
            hw->consec_errors = 0;
            return 0;
        }
        goto fail_err;
    }

    if (hw->backend == CE_HW_BACKEND_PLUGIN_V1 && hw->p_v1_decode) {
        if (hw->p_v1_decode(codec_type, in_data, in_len, dst_rgb565, dst_max_w, dst_max_h) == 0) {
            if (out_w) *out_w = dst_max_w;
            if (out_h) *out_h = dst_max_h;
            hw->consec_errors = 0;
            return 0;
        }
        goto fail_err;
    }

    if (codec_type == CE_CODEC_H264 && hw->backend == CE_HW_BACKEND_DMO_H264 && hw->dmo) {
        CE_DMO_OUTPUT_DATA_BUFFER odb;
        DWORD status = 0;
        HRESULT hr;

        hw->dmo_in_buf.buf = (BYTE *)in_data;
        hw->dmo_in_buf.max_len = in_len;
        hw->dmo_in_buf.cur_len = in_len;
        hr = hw->dmo->lpVtbl->ProcessInput(hw->dmo, 0, &hw->dmo_in_buf, 0x01,
                                           hw->dmo_pts, 333333);
        hw->dmo_pts += 333333;
        if (FAILED(hr)) goto fail_err;

        hw->dmo_out_buf.cur_len = 0;
        memset(&odb, 0, sizeof(odb));
        odb.pBuffer = &hw->dmo_out_buf;
        hr = hw->dmo->lpVtbl->ProcessOutput(hw->dmo, 0, 1, &odb, &status);
        if (SUCCEEDED(hr) && hw->dmo_out_buf.cur_len > 0) {
            CE_HWDEC_FRAME fr;
            fill_frame_from_linear_buf(&fr, hw->dmo_out_mem, hw->dmo_pixfmt,
                                       hw->dmo_w, hw->dmo_h, hw->dmo_bottom_up);
            ce_hw_convert_to_rgb565(&fr, dst_rgb565, dst_stride_px, dst_max_w, dst_max_h, out_w, out_h);
            hw->consec_errors = 0;
            return 0;
        }
        if (hr == S_FALSE) return -2;
        goto fail_err;
    }

    if (codec_type == CE_CODEC_H264 && hw->backend == CE_HW_BACKEND_DSHOW_H264 && hw->ds_mem_in) {
        HRESULT hr;
        hw->ds_in_sample.buf        = (BYTE *)in_data;
        hw->ds_in_sample.max_len    = (long)in_len;
        hw->ds_in_sample.actual_len = (long)in_len;
        hw->ds_in_sample.t_start    = hw->ds_pts;
        hw->ds_in_sample.t_end      = hw->ds_pts + 333333;
        hw->ds_in_sample.sync_point = TRUE;
        hw->ds_pts += 333333;

        hw->ds_sink.dst_rgb565    = dst_rgb565;
        hw->ds_sink.dst_stride_px = dst_stride_px;
        hw->ds_sink.dst_max_w     = dst_max_w;
        hw->ds_sink.dst_max_h     = dst_max_h;
        hw->ds_sink.got_frame     = 0;

        hr = hw->ds_mem_in->lpVtbl->Receive(hw->ds_mem_in, (CE_IMediaSample *)&hw->ds_in_sample);
        hw->ds_sink.dst_rgb565 = NULL;

        if (SUCCEEDED(hr) && hw->ds_sink.got_frame) {
            if (out_w) *out_w = hw->ds_sink.decoded_w;
            if (out_h) *out_h = hw->ds_sink.decoded_h;
            hw->consec_errors = 0;
            return 0;
        }
        if (SUCCEEDED(hr)) return -2;
        goto fail_err;
    }

    return -1;

fail_err:
    hw->consec_errors++;
    if (hw->consec_errors == HW_MAX_CONSECUTIVE_ERRORS) {
        ce_boot_log("HWDEC: Too many decode errors -> auto-fallback to SW ARMv4I");
        strcpy(hw->name, "SW ARMv4I (HW Fallback)");
    }
    return -1;
}
