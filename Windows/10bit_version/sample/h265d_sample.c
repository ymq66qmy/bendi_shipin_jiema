/*
 * Copyright (c), 2001-2021, Shenshu Technologies. Co., Ltd.
 */

#include <stdio.h>
#include <malloc.h>
#include <string.h>
#include <stdlib.h>
#include "ss_h265dec_api.h"
#include "ss_video_typedef.h"

#ifdef _MSC_VER
#include <Windows.h>
#include <time.h>
#else
#include <time.h>
#include <sys/time.h>
#endif

#define MAX_STREAM_FILE_LEN (512 * 1024 * 1024) /* max stream file len is 512M */

static void *H265D_Malloc(UINT32 channel_id, UINT32 size)
{
    return (void *)malloc(size);
}

static void H265D_Free(UINT32 channel_id, void *ptr)
{
    free(ptr);
}

static void H265D_Log(UINT32 channel_id, IVIDEO_ALG_LOG_LEVEL eLevel, INT8 *p_msg, ...)
{
}

static INT32 H265DecLoadAU(UINT8* pStream, UINT32 iStreamLen, UINT32* pFrameLen)
{
    UINT32 i;
    UINT32 state = 0xffffffff;
    BOOL32 bFrameStartFound = 0;
    BOOL32 bSliceStartFound = 0;

    *pFrameLen = 0;
    if (pStream == NULL || iStreamLen <= 4) { /* 4 is a algorithm param */
        return -1;
    }

    for (i = 0; i < iStreamLen; i++) {
        if ((state & 0xFFFFFF7E) >= 0x100 && (state & 0xFFFFFF7E) <= 0x13E) {
            if (bFrameStartFound == 1 || bSliceStartFound == 1) {
                if (((i + 1) < iStreamLen) && ((pStream[i + 1] >> 7) == 1)) { /* 7 is a algorithm param */
                    *pFrameLen = i - 4; /* 4 is a algorithm param */
                    return 0;
                }
            } else {
                bSliceStartFound = 1;
            }
        }

        /* find a vps, sps, pps */
        if ((state & 0xFFFFFF7E) == 0x140 || (state&0xFFFFFF7E) == 0x142 || (state&0xFFFFFF7E) == 0x144) {
            if (bSliceStartFound == 1) {
                bSliceStartFound = 1;
            } else if (bFrameStartFound == 1) {
                *pFrameLen = i - 4; /* 4 is a algorithm param */
                return 0;
            } else {
                bFrameStartFound = 1;
            }
        }
        state = (state << 8) | pStream[i]; /* 8 is a algorithm param */
    }

    *pFrameLen = i;
    return -1;
}

static INT64 GetTime_ms(void)
{
#ifdef _MSC_VER
    LARGE_INTEGER m_nFreq;
    LARGE_INTEGER m_nTime;

    QueryPerformanceFrequency(&m_nFreq);
    QueryPerformanceCounter(&m_nTime);

    return m_nTime.QuadPart*1000 / m_nFreq.QuadPart; /* 1000 is a algorithm param */

#elif defined(__GNUC__)
    struct timeval tv_date;
    gettimeofday(&tv_date, NULL);
    return (INT64)tv_date.tv_sec * 1000 + (INT64)tv_date.tv_usec / 1000; /* 1000 is a algorithm param */
#endif
}

static void H265DecInitParam(IH265D_INIT_PARAM *pstInitParam)
{
    pstInitParam->uiChannelID   = 0;
    pstInitParam->iMaxWidth     = 1920; /* 1920 : set the max dec width 1920 */
    pstInitParam->iMaxHeight    = 1088; /* 1088 : set the max dec height 1088 */
    pstInitParam->iMaxRefNum    = 15; /* 15 : set the max dec ref num 15 */
    pstInitParam->uiBitDepth    = 10; /* 10 : set the dec bitdepth 10 */
    pstInitParam->iMaxVPSNum    = 16; /* 16 : set the max dec vps num 16 */
    pstInitParam->iMaxSPSNum    = 16; /* 16 : set the max dec sps num 16 */
    pstInitParam->iMaxPPSNum    = 64; /* 64 : set the max dec pps num 64 */
    pstInitParam->uiMvcEnable   = 1;
    pstInitParam->uiOutputLayer = 0;

    pstInitParam->eThreadType =  IH265D_MULTI_THREAD;
    pstInitParam->eOutputOrder = IH265D_DISPLAY_ORDER;

    pstInitParam->MallocFxn  = H265D_Malloc;
    pstInitParam->FreeFxn    = H265D_Free;
    pstInitParam->LogFxn     = H265D_Log;
}

static void H265DecSaveFile(FILE *fpOutFile, FILE *fpOutFileIL, IH265DEC_OUTARGS *pstOutArgs)
{
    // layer output
    if (fpOutFile != NULL && pstOutArgs->uiLayerIdx == 0) {
        UINT32 i;
        UINT32 j;
        UINT8 Const_0[1] = {0};
        if (pstOutArgs->uiBitDepthY == 8) { /* 8 : bitdepth 8 */
            if (pstOutArgs->uiBitDepthC == 8) { /* 8 : bitdepth 8 */
                for (i = 0; i < pstOutArgs->uiDecHeight; i++) {
                    fwrite(pstOutArgs->pucOutYUV[0] + i * pstOutArgs->uiYStride, 1, pstOutArgs->uiDecWidth, fpOutFile);
                }
            } else {
                for (i = 0; i < pstOutArgs->uiDecHeight; i++) {
                    for (j = 0; j < pstOutArgs->uiDecWidth; j++) {
                        fwrite(pstOutArgs->pucOutYUV[0] + i * pstOutArgs->uiYStride+j, 1, 1, fpOutFile);
                        fwrite(Const_0, 1, 1, fpOutFile);
                    }
                }
            }
        } else {
            for (i = 0; i < pstOutArgs->uiDecHeight; i++) {
                fwrite(pstOutArgs->pucOutYUV[0] + i * pstOutArgs->uiYStride*sizeof(INT16),
                    1, pstOutArgs->uiDecWidth*sizeof(INT16), fpOutFile);
            }
        }
        // layer output
        if (pstOutArgs->uiBitDepthC == 8) { /* 8 : bitdepth 8 */
            if (pstOutArgs->uiBitDepthY == 8) { /* 8 : bitdepth 8 */
                for (i = 0; i < ((pstOutArgs->uiDecHeight) >> 1); i++) {
                    fwrite(pstOutArgs->pucOutYUV[1] + i*pstOutArgs->uiUVStride,
                        1, (pstOutArgs->uiDecWidth>>1), fpOutFile);
                }
                for (i = 0; i < ((pstOutArgs->uiDecHeight) >> 1); i++) {
                    fwrite(pstOutArgs->pucOutYUV[2] + i * pstOutArgs->uiUVStride, /* 2 array index */
                        1, (pstOutArgs->uiDecWidth>>1), fpOutFile);
                }
            } else {
                for (i = 0; i < ((pstOutArgs->uiDecHeight) >> 1); i++) {
                    for (j = 0; j < ((pstOutArgs->uiDecWidth) >> 1); j++) {
                        fwrite(pstOutArgs->pucOutYUV[1] + i * pstOutArgs->uiUVStride + j, 1, 1, fpOutFile);
                        fwrite(Const_0, 1, 1, fpOutFile);
                    }
                }
                for (i = 0; i < ((pstOutArgs->uiDecHeight) >> 1); i++) {
                    for (j = 0; j < ((pstOutArgs->uiDecWidth) >> 1); j++) {
                        /* 2 array index */
                        fwrite(pstOutArgs->pucOutYUV[2] + i * pstOutArgs->uiUVStride + j, 1, 1, fpOutFile);
                        fwrite(Const_0, 1, 1, fpOutFile);
                    }
                }
            }
        } else {
            for (i = 0; i < ((pstOutArgs->uiDecHeight) >> 1); i++) {
                fwrite(pstOutArgs->pucOutYUV[1] + i * pstOutArgs->uiUVStride * sizeof(INT16), 1,
                    (pstOutArgs->uiDecWidth >> 1) * sizeof(INT16), fpOutFile);
            }
            for (i = 0; i < ((pstOutArgs->uiDecHeight) >> 1); i++) {
                fwrite(pstOutArgs->pucOutYUV[2] + i * pstOutArgs->uiUVStride * sizeof(INT16), 1, /* 2 array index */
                    (pstOutArgs->uiDecWidth >> 1) * sizeof(INT16), fpOutFile);
            }
        }
    }
    if (fpOutFileIL != NULL && pstOutArgs->uiLayerIdx == 1) {
        UINT32 i;
        for (i = 0;i < pstOutArgs->uiDecHeight; i++) {
            fwrite(pstOutArgs->pucOutYUV[0] + i * pstOutArgs->uiYStride, 1, pstOutArgs->uiDecWidth, fpOutFileIL);
        }
        for (i = 0;i < ((pstOutArgs->uiDecHeight) >> 1); i++) {
            fwrite(pstOutArgs->pucOutYUV[1] + i * pstOutArgs->uiUVStride, 1, pstOutArgs->uiDecWidth >> 1, fpOutFileIL);
        }
        for (i = 0;i < ((pstOutArgs->uiDecHeight) >> 1); i++) {
            /* 2 array index */
            fwrite(pstOutArgs->pucOutYUV[2] + i * pstOutArgs->uiUVStride, 1, pstOutArgs->uiDecWidth >> 1, fpOutFileIL);
        }
    }
}

int main(int argc, char** argv)
{
    FILE *fpInFile = NULL;
    FILE *fpOutFile = NULL;
    FILE *fpOutFileIL = NULL;
    INT32 iRet;
    INT32 iInputParam;
    UINT8 *pInputStream = NULL;
    UINT8 *pStream = NULL;
    UINT32 uiChannelId = 0x00112233;
    UINT32 iFrameIdx = 0;
    BOOL32 bStreamEnd = 0;
    INT64 iFileLen;
    INT32 LoadCount = 0;
    INT32 time;
    INT64 StartTime, EndTime;

    IH265DEC_HANDLE hDecoder = NULL;
    IH265D_INIT_PARAM stInitParam = {0};
    IH265DEC_INARGS stInArgs;
    IH265DEC_OUTARGS stOutArgs = {0};
    IVIDEO_ALG_VERSION_STRU stVersion;

    if (IH265D_OK == SS_H265D_GetVersion(&stVersion)) {
        printf("Version: %s\nReleaseTime %s\n\n", stVersion.cVersionChar, stVersion.cReleaseTime);
    }

    if (argc < 2) { /* 2 param num */
        printf("Comand Example:\n");
        printf("h265_dec_w.exe [-i streamfile] [-o yuvfile] \n\n");
        return 0;
    }

    /* parse optional parameters */
    for (iInputParam = 1; iInputParam < argc; iInputParam++) {
        if (strcmp("-i", argv[iInputParam]) == 0 && (iInputParam + 1) < argc) {
            fpInFile = fopen(argv[++iInputParam], "rb");
            if (fpInFile == NULL) {
                goto exitmain;
            }
        } else if (strcmp("-o", argv[iInputParam]) == 0 && (iInputParam + 1) < argc) {
            /* open yuv file */
            fpOutFile = fopen(argv[++iInputParam], "wb");
            if (fpOutFile == NULL) {
                goto exitmain;
            }
        } else if (strcmp("-p", argv[iInputParam]) == 0 && (iInputParam + 1) < argc) {
            /* open yuv file */
            fpOutFileIL = fopen(argv[++iInputParam], "wb");
            if (fpOutFileIL == NULL) {
                goto exitmain;
            }
        }
    }

    if (fpInFile == NULL) {
        goto exitmain;
    }

    iRet = fseek(fpInFile, 0, SEEK_END);
    if (iRet != 0) {
        goto exitmain;
    }

    iFileLen = ftell(fpInFile);
    if (iFileLen <= 0 || iFileLen > MAX_STREAM_FILE_LEN) {
        goto exitmain;
    }

    iRet = fseek(fpInFile, 0, SEEK_SET);
    if (iRet != 0) {
        goto exitmain;
    }

    pInputStream = (unsigned char *) malloc(iFileLen);
    if (pInputStream == NULL) {
        goto exitmain;
    }

    iRet = fread(pInputStream, 1, iFileLen, fpInFile);
    if (iRet <= 0) {
        goto exitmain;
    }
    pStream = pInputStream;

    /* create decode handle */
    H265DecInitParam(&stInitParam);
    iRet = SS_H265D_Create(&hDecoder, &stInitParam);
    if (IH265D_OK != iRet) {
        goto exitmain;
    }

    /* count decoding time: start */
    StartTime = GetTime_ms();

    while (!bStreamEnd) {
        INT32 iNaluLen;
        H265DecLoadAU(pStream, iFileLen, &iNaluLen);

        stInArgs.eDecodeMode = iNaluLen > 0 ? IH265D_DECODE : IH265D_DECODE_END;
        stInArgs.pStream = pStream;
        stInArgs.uiStreamLen = iNaluLen;

        pStream += iNaluLen;
        iFileLen -= iNaluLen;
        LoadCount++;

        stOutArgs.eDecodeStatus = -1;
        stOutArgs.uiBytsConsumed = 0;

        // if return value if IH265D_STATUS_NEED_MORE_BITS, read more bits from files
        while (stOutArgs.eDecodeStatus != IH265D_STATUS_NEED_MORE_BITS) {
            // decode end
            if (stOutArgs.eDecodeStatus == IH265D_STATUS_NO_PICTURE) {
                bStreamEnd = 1;
                break;
            }
            // output decoded pictures
            if (stOutArgs.eDecodeStatus == IH265D_STATUS_GETDISPLAY) {
                H265DecSaveFile(fpOutFile, fpOutFileIL, &stOutArgs);
                iFrameIdx++;
            }

            // decode bins
            stInArgs.pStream += stOutArgs.uiBytsConsumed;
            stInArgs.uiStreamLen -= stOutArgs.uiBytsConsumed;

            iRet = SS_H265D_DecodeFrame(hDecoder, &stInArgs, &stOutArgs);
            if ((iRet != IH265D_OK) && (iRet != IH265D_NEED_MORE_BITS)) {
                if (iFileLen == 0) {
                    bStreamEnd = 1;
                }
                break;
            }
        }
    }

    /* count decoding time: end */
    EndTime = GetTime_ms();
    time = (INT32)(EndTime  - StartTime);
    printf("\n uiDecWidth = %d, uiDecHeight = %d, time= %d ms\n", stOutArgs.uiDecWidth, stOutArgs.uiDecHeight, time);
    printf("%d frames\n", iFrameIdx);
    printf("fps: %d\n", iFrameIdx * 1000 / (time+1)); /* 1000 algorithm param */

exitmain:
    if (fpInFile != 0) {
        fclose(fpInFile);
    }
    if (fpOutFile != 0) {
        fclose(fpOutFile);
    }
    if (fpOutFileIL != 0) {
        fclose(fpOutFileIL);
    }
    if (hDecoder != NULL) {
        SS_H265D_Delete(hDecoder);
    }

    if (pInputStream != NULL) {
        free(pInputStream);
        pInputStream = NULL;
    }

    return 0;
}
