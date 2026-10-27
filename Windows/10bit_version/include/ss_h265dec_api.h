/*
 * Copyright (c), 2001-2021, Shenshu Technologies. Co., Ltd.
 */

#ifndef __SS_H265D_API_H__  /* Macro sentry to avoid redundant including */
#define __SS_H265D_API_H__

#include "ss_video_typedef.h"

#ifdef __cplusplus
extern "C"{
#endif


/******************************************************************************
*                             Dynamic and static lib config
*******************************************************************************/
#if defined(_MSC_VER)

#if defined(SS_DEC_ALG_EXPORTS_DLL)
#define SS_DEC_ALG_EXPORT_API extern __declspec(dllexport)
#elif defined(SS_DEC_ALG_EXPORTS_LIB)
#define SS_DEC_ALG_EXPORT_API extern __declspec(dllimport)
#else
#define SS_DEC_ALG_EXPORT_API
#endif

#define inline __inline

#elif defined(__GNUC__)
#define SS_DEC_ALG_EXPORT_API
#else
#define SS_DEC_ALG_EXPORT_API
#endif

typedef void* IH265DEC_HANDLE;   // Decoder handle

// Decoder status info
typedef enum {
    DECODER_INVALID = 0x00224466,   // Decoder invalid status
    DECODER_VALID   = 0x11335577,   // Decoder created status
} DECODER_STATUS;

// Supported slice type
typedef enum {
    IH265D_B_SLICE = 0,
    IH265D_P_SLICE = 1,
    IH265D_I_SLICE = 2
} SLICE_TYPE;

typedef enum tagH265D_FRAMETYPE {
    IH265D_FRAME_I = 0,
    IH265D_FRAME_P,
    IH265D_FRAME_B,
    IH265D_FRAME_UNKNOWN
} H265D_FRAMETYPE;

typedef enum tagH265D_DECODEMODE {
    IH265D_DECODE     = 0,       // Safe decode
    IH265D_DECODE_END            // Decode over and decoder output the residual picture
} H265D_DECODEMODE;

typedef enum tagH265D_DECODESTATUS {
    IH265D_STATUS_GETDISPLAY     = 0,
    IH265D_STATUS_NEED_MORE_BITS,
    IH265D_STATUS_NO_PICTURE,
    IH265D_STATUS_ERR_HANDLE
} H265D_DECODESTATUS;

// Thread type
typedef enum tagH265D_THREADTYPE {
    IH265D_SINGLE_THREAD     = 0,
    IH265D_MULTI_THREAD
} H265D_THREADTYPE;

// Output order
typedef enum tagH265D_OUTPUTORDER {
    IH265D_DECODE_ORDER     = 0,       // Output by decoder order
    IH265D_DISPLAY_ORDER               // Output by display order
} H265D_OUTPUTORDER;

typedef struct tagH265D_USERDATA {
    UINT32  uiUserDataType;              // User data type
    UINT32  uiUserDataSize;              // User data size
    UINT8   *pucData;                    // User data buffer

    struct tagH265D_USERDATA  *pNext;      // Direct next user data
} H265D_USERDATA;

// The inside picture buffer provided by outside
typedef struct tagH265D_OUTPUTBUFFER {
    BOOL32 bRefresh;
    INT32  iPicWidth;
    INT32  iPicHeight;
    INT32  iBufferNum;

    UINT8 *pucData[100];
} H265D_OUTBUFFER;

typedef struct tagIH265D_INIT_PARAM {
    UINT32  uiChannelID;                // [in] channel ID, used for channel info
    INT32   iMaxWidth;                  // [in] maximum width,[8, 16384]
    INT32   iMaxHeight;                 // [in] maximum height,[8, 16384]
    INT32   iMaxRefNum;                 // [in] maximum reference num,[0,15]
    INT32   iMaxVPSNum;                 // [in] maximum vps num,[1,16]
    INT32   iMaxSPSNum;                 // [in] maximum sps num,[1,16]
    INT32   iMaxPPSNum;                 // [in] maximum pps num,[1,64]

    UINT32  uiBitDepth;                 // [in] bitdepth,8 or 10
    BOOL32  uiMvcEnable;                // [in] mvcEnable 1: MVC Enable; 0: MVC Disable.support max layer num 2
    UINT32  uiOutputLayer;              // [in] output layer index [0,1]

    H265D_THREADTYPE  eThreadType;     // thread type,0: singal thread; 1: multi thread
    H265D_OUTPUTORDER eOutputOrder;    // output type only used for DecodeFrame mode
    H265D_USERDATA    *pstUserData;

    IVIDEO_ALG_MALLOC_FXN  MallocFxn;
    IVIDEO_ALG_FREE_FXN    FreeFxn;
    IVIDEO_ALG_LOG_FXN     LogFxn;     // log output callback function
} IH265D_INIT_PARAM;


typedef struct tagIH265DEC_INARGS {
    UINT8  *pStream;
    UINT32 uiStreamLen;
    UINT64 uiTimeStamp;
    H265D_DECODEMODE eDecodeMode; // 0:DEC_FRAME; 1:DEC_AU

#if defined(OUTPUT_TEST_ARM) && OUTPUT_TEST_ARM == 1
    H265D_OUTBUFFER stOutBuffer;
#endif
} IH265DEC_INARGS;

typedef struct tagCU_OUTPUT_INFO {
    UINT32 uiCuNumIntra4;
    UINT32 uiCuNumIntra8;
    UINT32 uiCuNumIntra16;
    UINT32 uiCuNumIntra32;
    UINT32 uiCuNumIntra64;
    UINT32 uiCuNumPcm4;
    UINT32 uiCuNumPcm8;
    UINT32 uiCuNumPcm16;
    UINT32 uiCuNumPcm32;
    UINT32 uiCuNumPcm64;
    UINT32 uiCuNumInter8;
    UINT32 uiCuNumInter16;
    UINT32 uiCuNumInter32;
    UINT32 uiCuNumInter64;
    UINT32 uiCuNumSkip8;
    UINT32 uiCuNumSkip16;
    UINT32 uiCuNumSkip32;
    UINT32 uiCuNumSkip64;
} CU_OUTPUT_INFO;


typedef struct tagIH265DEC_OUTARGS {
    UINT32              uiChannelID; // [out] channel ID, used for identify channel info
    UINT32              uiBytsConsumed;

    UINT64              uiTimeStamp;
    H265D_FRAMETYPE    eFrameType;
    H265D_DECODESTATUS eDecodeStatus;

    UINT32              uiDecWidth;
    UINT32              uiDecHeight;
    UINT32              uiYStride;
    UINT32              uiUVStride;

    UINT32              uiBitDepthY;               // luma bitdepth
    UINT32              uiBitDepthC;               // chroma bitdepth
    INT32                 iDisplayPrimariesX0;     // hdr10 luma x coordinate
    INT32                 iDisplayPrimariesX1;     // hdr10  Cb  x coordinate
    INT32                 iDisplayPrimariesX2;     // hdr10  Cr  x coordinate
    INT32                 iDisplayPrimariesY0;     // hdr10 luma y coordinate
    INT32                 iDisplayPrimariesY1;     // hdr10  Cb  y coordinate
    INT32                 iDisplayPrimariesY2;     // hdr10  Cr  y coordinate
    INT32                 iWhitePointX;            // hdr10 white point x coordinate
    INT32                 iWhitePointY;            // hdr10 white point y coordinate
    INT32                 iMaxDisplayMasteringLuma; // max hdr10 luma level
    INT32                 iMinDisplayMasteringLuma; // min hdr10 luma level
    INT32                 iMaxContentLightLevel;    // max hdr10 content light level
    INT32                 iMaxPicAverageLightLevel; // min hdr10 content light level

#if defined(OUTPUT_TEST_ARM) && OUTPUT_TEST_ARM == 1
    UINT32              uiCropLeft;
    UINT32              uiCropTop;
    UINT32              uiCropWidth;
    UINT32              uiCropHeight;
#endif

    UINT8               *pucOutYUV[3]; // YUV address, store YUV in order

    // bitlen
    UINT32              uiCodingBytesOfCurFrm;
    // sei
    H265D_USERDATA     stUserData;
    // vui
    UINT32              uiAspectRatioIdc;
    UINT32              uiSarWidth;
    UINT32              uiSarHeight;

    // vps
    UINT32              uiVpsNumUnitsInTick;
    UINT32              uiVpsTimeScale;
    // cuinfo
    CU_OUTPUT_INFO      stCuOutInfo;
    // errorinfo
    BOOL32              bIsError;

    UINT32              uiLayerIdx;
    UINT32              uiPoc;
} IH265DEC_OUTARGS;

/*******************************************************************************
* All error code are negative value
* bit[31:24]: show if it has error, 0xF0 for fatal error, need to exit;
  warning error such as 0xE0, decoder can not ensure validity
* bit[23:16]: show error algorithm, 40 for H.265
* bit[15:0] : show inside error, 1xxxx for general error, 2xxxx for init error,
  3xxxx for control error, 4xxxx for process error, 5xxxx for delete error..
*******************************************************************************/
typedef enum tagIH265D_RETURN {
    // Suceess return
    IH265D_OK                        = 0,              // Call ok
    IH265D_NEED_MORE_BITS            = 1,              // Call ok, but need more bit for a frame
    IH265D_FIND_NEW_PIC              = 2,
#if defined(OUTPUT_TEST_ARM) && OUTPUT_TEST_ARM == 1
    IH265D_NEED_CHANGE_SIZE          = 3,
#endif

    // Warning return code
    IH265D_NAL_HEADER_WARNING		= 0x00000004,
    IH265D_VPS_WARNING				= 0x00000008,
    IH265D_SPS_WARNING				= 0x00000010,
    IH265D_PPS_WARNING				= 0x00000020,
    IH265D_SLICEHEADER_WARNING		= 0x00000040,
    IH265D_SLICEDATA_WARNING		= 0x00000080,

    // General error
    IH265D_INVALID_ARGUMENT          = 0xF0401000,     // Input parameter is wrong
    IH265D_DECODER_NOT_CREATE,                         // Decoder not creted

    // Init error
    IH265D_MALLOC_FAIL               = 0xF0402000,     // memory malloc failed
    IH265D_INVALID_MAX_WIDTH,                          // maximum width exceed limit
    IH265D_INVALID_MAX_HEIGHT,                         // maximum height exceed limit
    IH265D_INVALID_MAX_REF_PIC,                        // maximum reference num exceed limit
    IH265D_INVALID_MAX_VPS_NUM,                        // maximum vps num exceed limit
    IH265D_INVALID_MAX_SPS_NUM,                        // maximum sps num exceed limit
    IH265D_INVALID_MAX_PPS_NUM,                        // maximum pps num exceed limit
    IH265D_INVALID_THREAD_CONTROL,                     // error thread control
    IH265D_INVALID_MALLOC_FXN,                         // malloc callback function pointer invalid
    IH265D_INVALID_FREE_FXN,                           // free callback function pointer invalid
    IH265D_INVALID_LOG_FXN,                            // log callback function pointer invalid
    IH265D_STREAMBUF_NULL,                             // decoder input stram buf is empty
    IH265D_INVALID_STREAMBUF_LENGTH,                   // decoder input stream lenth error
    IH265D_YUVBUF_NULL,                                // decoder output yuv buffer pointer is NULL
    IH265D_YUVBUF_ADDR_NOT_ALIGN_16,                   // decoder output yuv buffer address not alignment by 16 byte
    IH265D_POSTPROCESS_ERR,                            // postprocess select error
    IH265D_ERRCONCEAL_ERR,                             // error canceal parameter config error

    // Decode error
    IH265D_NAL_HEADER_ERR              = 0xF0404001,   // NAL decode error
    IH265D_VPS_ERR                     = 0xF0404002,   // vps decode error
    IH265D_SPS_ERR                     = 0xF0404003,   // sps decode error
    IH265D_PPS_ERR                     = 0xF0404004,   // pps decode error
    IH265D_SLICEHEADER_ERR             = 0xF0404005,   // sliceheader decode error
    IH265D_SLICEDATA_ERR               = 0xF0404006,   // slicedata decode error
    // Decode warning
    IH265D_FRAME_DECODE_WARN           = 0xE0404007,    /* frame data warning, the stream may has error code,
     output yuv picture quality can not be provided */
    IH265D_THREAD_ERROR                = 0xE0404008,    // multi thread error
    IH265D_BITDEPTH_ERROR              = 0xE0404009     // bitdepth error
} IH265D_RETURN;

/******************************************************************************
* Instruction : create decoder handle
*
* Param : phDecoder   - [out] decoder handle pointer
*         pstInitParam- [in]  decoder init config parameter set address
*
* Return Value :  Success return IH265D_OK
*           Failed return other return code
*******************************************************************************/
SS_DEC_ALG_EXPORT_API INT32 SS_H265D_Create(IH265DEC_HANDLE *phDecoder, IH265D_INIT_PARAM *pstInitParam);

/******************************************************************************
* Instruction : decode a frame data
*
* Param   :  hDecoder    - [in]  decoder handle
*           pstInArgs   - [in]  input parameter struct pointer
*           pstOutArgs  - [out] output parameter struct pointer
*
* Return Value :  Success return IH265D_OK
*           Failed return other return code
*******************************************************************************/
SS_DEC_ALG_EXPORT_API INT32 SS_H265D_DecodeAU(IH265DEC_HANDLE hDecoder, IH265DEC_INARGS *pstInArgs,
    IH265DEC_OUTARGS *pstOutArgs);

SS_DEC_ALG_EXPORT_API INT32 SS_H265D_DecodeFrame(IH265DEC_HANDLE hDecoder, IH265DEC_INARGS *pstInArgs,
    IH265DEC_OUTARGS *pstOutArgs);

/******************************************************************************
* Instruction : delete decoder
*
* Param   :  hDecoder - [in] decoder handle
*
* Return Value :  Success return IH265D_OK
*           Failed return other return code
*******************************************************************************/
SS_DEC_ALG_EXPORT_API INT32 SS_H265D_Delete(IH265DEC_HANDLE hDecoder);

/******************************************************************************
* Instruction : get decoder version
*
* Param   :  pstVersion - [out] version number struct pointer
*
* Return Value :  Success return IH265D_OK
*           Failed return other return code
*******************************************************************************/
SS_DEC_ALG_EXPORT_API INT32 SS_H265D_GetVersion(IVIDEO_ALG_VERSION_STRU *pstVersion);

#ifdef __cplusplus
}
#endif
#endif /* __SS_H265D_API_H__ */