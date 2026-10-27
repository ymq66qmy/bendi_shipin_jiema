/*
 * Copyright (c), 2001-2021, Shenshu Technologies. Co., Ltd.
 */

#ifndef __SS_VIDEO_TYPEDEF_H__
#define __SS_VIDEO_TYPEDEF_H__

#ifdef __cplusplus
#if __cplusplus
extern "C" {
#endif    /* __cpluscplus */
#endif    /* __cpluscplus */

/******************************************************************************
*                             Redefine Data Type
*******************************************************************************/
// Redefine integer data type
typedef signed char        INT8;
typedef signed short       INT16;
typedef signed int         INT32;
typedef unsigned char      UINT8;
typedef unsigned short     UINT16;
typedef unsigned int       UINT32;

#if defined(__GNUC__)
typedef          long long INT64;
typedef unsigned long long UINT64;
#else
typedef          __int64   INT64;
typedef unsigned __int64   UINT64;
#endif

// Redefine float data type
typedef float              FLOAT32;
typedef double             FLOAT64;

// Redefine bool data type
typedef char               BOOL8;
typedef short              BOOL16;
typedef int                BOOL32;

#ifndef TRUE
#define TRUE               1
#endif

#ifndef FALSE
#define FALSE              0
#endif

#define OUTPUT_TEST_ARM              0


/******************************************************************************
*                      version info/ log level/ callback func
*******************************************************************************/
// Version
#define IVIDEO_ALG_VERSION_LENGTH   48      // version array lenth
#define IVIDEO_ALG_TIME_LENGTH      28      // module compile time array lenth
typedef struct tagIVIDEO_ALG_VERSION {
    INT8    cVersionChar[IVIDEO_ALG_VERSION_LENGTH];   // library version
    INT8    cReleaseTime[IVIDEO_ALG_TIME_LENGTH];      // compiled time
    UINT32  uiCompileVersion;                            // compiler version
} IVIDEO_ALG_VERSION_STRU;

// Log level
typedef enum tagIVIDEO_ALG_LOG_LEVEL {
    IVIDEO_ALG_LOG_ERROR = 0,   // log for error
    IVIDEO_ALG_LOG_WARNING,     // log for waring
    IVIDEO_ALG_LOG_INFO,        // log for help
    IVIDEO_ALG_LOG_DEBUG        // print debug info, used for developer debug
} IVIDEO_ALG_LOG_LEVEL;

typedef enum tagIVIDEO_ALG_CMD {
    IVIDEO_ALG_CMD_SETPARAM = 0,   // set dynamic param
    IVIDEO_ALG_CMD_GETPARAM        // get dynamic param
} IVIDEO_ALG_CMD;

/******************************************************************************
* Instruction : memory create callback func type
*
* Param : uiChannelID - [in] channel ID
*         uiSize      - [in] memory size
*
* Return Value :  Success return memory address
*           Failed return NULL
*******************************************************************************/
typedef void *(* IVIDEO_ALG_MALLOC_FXN)(UINT32 uiChannelID, UINT32 uiSize);

/******************************************************************************
* Instruction   :  memory free callback func type
*
* Param   :  uiChannelID - [in] channel ID
*            pMem        - [in] memory address
*
* Return Value :  Null
*******************************************************************************/
typedef void  (* IVIDEO_ALG_FREE_FXN)(UINT32 uiChannelID, void *pMem);

/******************************************************************************
* Instruction   :  log callback func type
*
* Param  :  uiChannelID - [in] channel ID
*           eLevel      - [in] set log level
*           pszMsg      - [in] log info(string)
*           ...         - [in] changeable param
*
* Return Value :  Null
*******************************************************************************/
typedef void  (* IVIDEO_ALG_LOG_FXN)(UINT32 uiChannelID, IVIDEO_ALG_LOG_LEVEL eLevel, INT8 *pszMsg, ...);


#ifdef __cplusplus
#if __cplusplus
}
#endif    /* __cpluscplus */
#endif    /* __cpluscplus */

#endif /*  __SS_VIDEO_TYPEDEF_H__ */