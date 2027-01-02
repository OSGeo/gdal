/******************************************************************************
 *
 * Name:     cpl.i
 * Project:  GDAL Python Interface
 * Purpose:  GDAL Core SWIG Interface declarations.
 * Author:   Kevin Ruland, kruland@ku.edu
 *
 ******************************************************************************
 * Copyright (c) 2005, Kevin Ruland
 *
 * SPDX-License-Identifier: MIT
 *****************************************************************************/

%include constraints.i

#ifdef SWIGCSHARP
typedef enum
{
    CE_None = 0,
    CE_Log = 1,
    CE_Warning = 2,
    CE_Failure = 3,
    CE_Fatal = 4
} CPLErr;
#endif

%inline %{
typedef char retStringAndCPLFree;
%}

%apply (const char *utf8_string) { (const char* path) };

%apply Pointer NONNULL {const char *message};
%inline %{
  void Debug( const char *msg_class, const char *message ) {
    CPLDebug( msg_class, "%s", message );
  }
%}
%clear (const char *message);

%inline %{
  CPLErr SetErrorHandler( CPLErrorHandler pfnErrorHandler = NULL, void* user_data = NULL )
  {
    if( pfnErrorHandler == NULL )
    {
        pfnErrorHandler = CPLDefaultErrorHandler;
    }

    CPLSetErrorHandlerEx( pfnErrorHandler, user_data );

    return CE_None;
  }
%}

%rename (SetCurrentErrorHandlerCatchDebug) CPLSetCurrentErrorHandlerCatchDebug;
void CPLSetCurrentErrorHandlerCatchDebug( int bCatchDebug );

#ifdef SWIGPYTHON

%nothread;

%{
extern "C" int CPL_DLL GDALIsInGlobalDestructor();

void CPL_STDCALL PyCPLErrorHandler(CPLErr eErrClass, CPLErrorNum err_no, const char* pszErrorMsg)
{
    if( GDALIsInGlobalDestructor() )
    {
        // this is typically during Python interpreter shutdown, and ends up in a crash
        // because error handling tries to do thread initialization.
        return;
    }

    PyObject* callable = (PyObject*)CPLGetErrorHandlerUserData();
    PyObject *psArgs;

    SWIG_PYTHON_THREAD_BEGIN_BLOCK;

    if (!PyCallable_Check(callable))
    {
        PyErr_SetString( PyExc_RuntimeError,
                         "PyCPLErrorHandler: Critical error: callback is not callable" );
    }
    else
    {
        PyObject* msg = GDALPythonObjectFromCStr(pszErrorMsg);
        psArgs = Py_BuildValue("(iiO)", eErrClass, err_no, msg );
        Py_XDECREF(msg);
        PyObject* ret = PyObject_CallObject(callable, psArgs);
        Py_XDECREF(ret);
        Py_XDECREF(psArgs);
    }

    SWIG_PYTHON_THREAD_END_BLOCK;
}
%}

/* We don't want errors to be cleared or thrown by this */
/* call */
%exception PushErrorHandler
{
    if( GetUseExceptions() ) bLocalUseExceptionsCode = FALSE;
    $action
}

%inline %{
  CPLErr PushErrorHandler( CPLErrorHandler pfnErrorHandler = NULL, void* user_data = NULL )
  {
    if( pfnErrorHandler == NULL )
        CPLPushErrorHandler(CPLQuietErrorHandler);
    else
        CPLPushErrorHandlerEx(pfnErrorHandler, user_data);
    return CE_None;
  }
%}

%exception PopErrorHandler
{
    if( GetUseExceptions() ) bLocalUseExceptionsCode = FALSE;
    $action
}

%inline %{
  void PopErrorHandler()
  {
     void* user_data = CPLGetErrorHandlerUserData();
     if( user_data != NULL )
     {
         SWIG_PYTHON_THREAD_BEGIN_BLOCK;
         Py_XDECREF((PyObject*)user_data);
         SWIG_PYTHON_THREAD_END_BLOCK;
     }
     CPLPopErrorHandler();
  }
%}

%thread;

#else
%inline %{
  CPLErr PushErrorHandler( char const * pszCallbackName = NULL ) {
    CPLErrorHandler pfnHandler = NULL;
    if( pszCallbackName == NULL || EQUAL(pszCallbackName,"CPLQuietErrorHandler") )
      pfnHandler = CPLQuietErrorHandler;
    else if( EQUAL(pszCallbackName,"CPLQuietWarningsErrorHandler") )
      pfnHandler = CPLQuietWarningsErrorHandler;
    else if( EQUAL(pszCallbackName,"CPLDefaultErrorHandler") )
      pfnHandler = CPLDefaultErrorHandler;
    else if( EQUAL(pszCallbackName,"CPLLoggingErrorHandler") )
      pfnHandler = CPLLoggingErrorHandler;

    if ( pfnHandler == NULL )
      return CE_Fatal;

    CPLPushErrorHandler( pfnHandler );

    return CE_None;
  }
%}
#endif

#ifdef SWIGJAVA
%inline%{
  void Error( CPLErr msg_class, int err_code, const char* msg ) {
    CPLError( msg_class, err_code, "%s", msg );
  }
%}
#else
%inline%{
  void Error( CPLErr msg_class = CE_Failure, int err_code = 0, const char* msg = "error" ) {
    CPLError( msg_class, err_code, "%s", msg );
  }
%}
#endif

%rename (PushErrorHandler) CPLPushErrorHandler;
%rename (PopErrorHandler) CPLPopErrorHandler;
%rename (ErrorReset) CPLErrorReset;
%rename (GetLastErrorNo) CPLGetLastErrorNo;
%rename (GetLastErrorType) CPLGetLastErrorType;
%rename (GetLastErrorMsg) CPLGetLastErrorMsg;
%rename (GetErrorCounter) CPLGetErrorCounter;
%rename (PushFinderLocation) CPLPushFinderLocation;
%rename (PopFinderLocation) CPLPopFinderLocation;
%rename (FinderClean) CPLFinderClean;
%rename (FindFile) CPLFindFile;
%rename (ReadDir) wrapper_VSIReadDirEx;
%rename (ReadDirRecursive) VSIReadDirRecursive;
%rename (Mkdir) VSIMkdir;
%rename (MkdirRecursive) VSIMkdirRecursive;
%rename (Rmdir) VSIRmdir;
%rename (RmdirRecursive) VSIRmdirRecursive;
%rename (AbortPendingUploads) VSIAbortPendingUploads;
%rename (Rename) VSIRename;
%rename (Move) wrapper_VSIMove;
%rename (GetActualURL) VSIGetActualURL;
%rename (GetSignedURL) wrapper_VSIGetSignedURL;
%rename (GetFileSystemsPrefixes) VSIGetFileSystemsPrefixes;
%rename (GetFileSystemOptions) VSIGetFileSystemOptions;
%rename (SetConfigOption) CPLSetConfigOption;
%rename (GetConfigOption) wrapper_CPLGetConfigOption;
%rename (GetGlobalConfigOption) wrapper_CPLGetGlobalConfigOption;
%rename (SetThreadLocalConfigOption) CPLSetThreadLocalConfigOption;
%rename (GetThreadLocalConfigOption) wrapper_CPLGetThreadLocalConfigOption;
%rename (SetCredential) wrapper_VSISetCredential;
%rename (GetCredential) wrapper_VSIGetCredential;
%rename (ClearCredentials) wrapper_VSIClearCredentials;
%rename (SetPathSpecificOption) VSISetPathSpecificOption;
%rename (GetPathSpecificOption) wrapper_VSIGetPathSpecificOption;
%rename (ClearPathSpecificOptions) wrapper_VSIClearPathSpecificOptions;
%rename (CPLBinaryToHex) CPLBinaryToHex;
%rename (CPLHexToBinary) CPLHexToBinary;
%rename (FileFromMemBuffer) wrapper_VSIFileFromMemBuffer;
%rename (Unlink) VSIUnlink;
%rename (HasThreadSupport) wrapper_HasThreadSupport;
%rename (NetworkStatsReset) VSINetworkStatsReset;
%rename (NetworkStatsGetAsSerializedJSON) VSINetworkStatsGetAsSerializedJSON;

%apply Pointer NONNULL {const char *pszScope};
retStringAndCPLFree*
GOA2GetAuthorizationURL( const char *pszScope );
%clear (const char *pszScope);

%apply Pointer NONNULL {const char *pszAuthToken};
retStringAndCPLFree*
GOA2GetRefreshToken( const char *pszAuthToken, const char *pszScope );
%clear (const char *pszAuthToken);

%apply Pointer NONNULL {const char *pszRefreshToken};
retStringAndCPLFree*
GOA2GetAccessToken( const char *pszRefreshToken, const char *pszScope );
%clear (const char *pszRefreshToken);

#if !defined(SWIGJAVA) && !defined(SWIGPYTHON)
void CPLPushErrorHandler( CPLErrorHandler );
#endif

#if !defined(SWIGPYTHON)
void CPLPopErrorHandler();
#endif

void CPLErrorReset();
void VSICurlClearCache();
void VSICurlPartialClearCache( const char* path );

#ifndef SWIGJAVA
%feature( "kwargs" ) EscapeString;
#endif

#ifdef SWIGJAVA
%apply (int nLen, unsigned char *pBuf ) {( int len, unsigned char *bin_string )};
%inline %{
retStringAndCPLFree* EscapeString(int len, unsigned char *bin_string , int scheme) {
    return CPLEscapeString((const char*)bin_string, len, scheme);
}

retStringAndCPLFree* EscapeString(const char* str, int scheme) {
    return CPLEscapeString(str, (str) ? strlen(str) : 0, scheme);
}
%}
%clear (int len, unsigned char *bin_string);
#elif defined(SWIGCSHARP)
%inline %{
retStringAndCPLFree* EscapeString(int len, char *bin_string , int scheme=CPLES_SQL) {
    return CPLEscapeString(bin_string, len, scheme);
}
%}
#elif defined(SWIGPYTHON)

%feature( "kwargs" ) wrapper_EscapeString;
%apply (int nLen, char *pBuf ) { (int len, char *bin_string)};
%inline %{
retStringAndCPLFree* wrapper_EscapeString(int len, char *bin_string , int scheme=CPLES_SQL) {
    return CPLEscapeString(bin_string, len, scheme);
}
%}
%clear (int len, char *bin_string);

%feature( "kwargs" ) EscapeBinary;
%apply (int nLen, char *pBuf ) { (int len, char *bin_string)};
%apply (size_t *nLen, char **pBuf) { (size_t *pnLenOut, char** pOut) };
%inline %{
void EscapeBinary(int len, char *bin_string, size_t *pnLenOut, char** pOut, int scheme=CPLES_SQL) {
    *pOut = CPLEscapeString(bin_string, len, scheme);
    *pnLenOut = *pOut ? strlen(*pOut) : 0;
}
%}
%clear (int len, char *bin_string);
%clear (size_t *pnLenOut, char* pOut);

#else
%apply (int nLen, char *pBuf ) { (int len, char *bin_string)};
%inline %{
char* EscapeString(int len, char *bin_string , int scheme=CPLES_SQL) {
    return CPLEscapeString(bin_string, len, scheme);
}
%}
%clear (int len, char *bin_string);
#endif

#if defined(SWIGPYTHON) || defined(SWIGCSHARP)
/* We don't want errors to be cleared or thrown by this */
/* call */
%exception CPLGetLastErrorNo
{
#ifdef SWIGPYTHON
%#ifdef SED_HACKS
    if( GetUseExceptions() ) bLocalUseExceptionsCode = FALSE;
%#endif
#endif
    result = CPLGetLastErrorNo();
}
#endif
int CPLGetLastErrorNo();

#if defined(SWIGPYTHON) || defined(SWIGCSHARP)
/* We don't want errors to be cleared or thrown by this */
/* call */
%exception CPLGetLastErrorType
{
#ifdef SWIGPYTHON
%#ifdef SED_HACKS
    if( GetUseExceptions() ) bLocalUseExceptionsCode = FALSE;
%#endif
#endif
    result = CPLGetLastErrorType();
}
int CPLGetLastErrorType();
#else
CPLErr CPLGetLastErrorType();
#endif

#if defined(SWIGPYTHON) || defined(SWIGCSHARP)
/* We don't want errors to be cleared or thrown by this */
/* call */
%exception CPLGetLastErrorMsg
{
#ifdef SWIGPYTHON
%#ifdef SED_HACKS
    if( GetUseExceptions() ) bLocalUseExceptionsCode = FALSE;
%#endif
#endif
    result = (char*)CPLGetLastErrorMsg();
}
#endif
const char *CPLGetLastErrorMsg();


#if defined(SWIGPYTHON) || defined(SWIGCSHARP)
/* We don't want errors to be cleared or thrown by this */
/* call */
%exception CPLGetErrorCounter
{
#ifdef SWIGPYTHON
%#ifdef SED_HACKS
    if( GetUseExceptions() ) bLocalUseExceptionsCode = FALSE;
%#endif
#endif
    result = CPLGetErrorCounter();
}
#endif
unsigned int CPLGetErrorCounter();


int VSIGetLastErrorNo();
const char *VSIGetLastErrorMsg();
void VSIErrorReset();

void CPLPushFinderLocation( const char * path );

void CPLPopFinderLocation();

void CPLFinderClean();

const char * CPLFindFile( const char *pszClass, const char *path );

%apply (char **CSL) {char **};
%inline {
char **wrapper_VSIReadDirEx( const char * path, int nMaxFiles = 0 )
{
    return VSIReadDirEx(path, nMaxFiles);
}
}
%clear char **;

%apply (char **CSL) {char **};
char **VSIReadDirRecursive( const char * path );
%clear char **;

#ifdef SWIGPYTHON
%rename (OpenDir) wrapper_VSIOpenDir;
%inline {
VSIDIR* wrapper_VSIOpenDir( const char * path,
                            int nRecurseDepth = -1,
                            char** options = NULL )
{
    return VSIOpenDir(path, nRecurseDepth, options);
}
}

%{
typedef struct
{
    char*        name;
    int          mode;
    GIntBig      size;
    GIntBig      mtime;
    bool         modeKnown;
    bool         sizeKnown;
    bool         mtimeKnown;
    char**       extra;
} DirEntry;
%}

struct DirEntry
{
%immutable;
    char*        name;
    int          mode;
    GIntBig      size;
    GIntBig      mtime;
    bool         modeKnown;
    bool         sizeKnown;
    bool         mtimeKnown;

%apply (char **dict) {char **};
    char**       extra;
%clear char **;
%mutable;

%extend {
  DirEntry( const DirEntry *entryIn ) {
    DirEntry *self = (DirEntry*) CPLMalloc( sizeof( DirEntry ) );
    self->name = CPLStrdup(entryIn->name);
    self->mode = entryIn->mode;
    self->size = entryIn->size;
    self->mtime = entryIn->mtime;
    self->modeKnown = entryIn->modeKnown;
    self->sizeKnown = entryIn->sizeKnown;
    self->mtimeKnown = entryIn->mtimeKnown;
    self->extra = CSLDuplicate(entryIn->extra);
    return self;
  }

  ~DirEntry() {
    CPLFree(self->name);
    CSLDestroy(self->extra);
    CPLFree(self);
  }

  bool IsDirectory()
  {
     return (self->mode & S_IFDIR) != 0;
  }

} /* extend */
} /* DirEntry */ ;

%rename (GetNextDirEntry) wrapper_VSIGetNextDirEntry;
%newobject wrapper_VSIGetNextDirEntry;
%apply Pointer NONNULL {VSIDIR* dir};
%inline {
DirEntry* wrapper_VSIGetNextDirEntry(VSIDIR* dir)
{
    const VSIDIREntry* vsiEntry = VSIGetNextDirEntry(dir);
    if( vsiEntry == nullptr )
    {
        return nullptr;
    }
    DirEntry* entry = (DirEntry*) CPLMalloc( sizeof( DirEntry ) );
    entry->name = CPLStrdup(vsiEntry->pszName);
    entry->mode = vsiEntry->nMode;
    entry->size = vsiEntry->nSize;
    entry->mtime = vsiEntry->nMTime;
    entry->modeKnown = vsiEntry->bModeKnown == TRUE;
    entry->sizeKnown = vsiEntry->bSizeKnown == TRUE;
    entry->mtimeKnown = vsiEntry->bMTimeKnown == TRUE;
    entry->extra = CSLDuplicate(vsiEntry->papszExtra);
    return entry;
}
}

%rename (CloseDir) VSICloseDir;
void VSICloseDir(VSIDIR* dir);

#endif

%apply Pointer NONNULL {const char * pszKey};
%apply (const char *utf8_string) { (const char* pszKey), (const char* pszValue), (const char* pszDefault) };

void CPLSetConfigOption( const char * pszKey, const char * pszValue );
void CPLSetThreadLocalConfigOption( const char * pszKey, const char * pszValue );

%inline {
const char *wrapper_CPLGetConfigOption( const char * pszKey, const char * pszDefault = NULL )
{
    return CPLGetConfigOption( pszKey, pszDefault );
}
const char *wrapper_CPLGetGlobalConfigOption( const char * pszKey, const char * pszDefault = NULL )
{
    return CPLGetGlobalConfigOption( pszKey, pszDefault );
}
const char *wrapper_CPLGetThreadLocalConfigOption( const char * pszKey, const char * pszDefault = NULL )
{
    return CPLGetThreadLocalConfigOption( pszKey, pszDefault );
}
}


%rename(GetConfigOptions) wrapper_GetConfigOptions;
#if defined(SWIGPYTHON) || defined(SWIGJAVA) || defined(SWIGCSHARP)
%apply (char **dictAndCSLDestroy) { char ** };
#else
%apply (char **) { char ** };
#endif
%inline {
char** wrapper_GetConfigOptions() {
    char ** papszOpts = CPLGetConfigOptions();
    char ** papszTLOpts = CPLGetThreadLocalConfigOptions();

    papszOpts = CSLMerge(papszOpts, papszTLOpts);

    CSLDestroy(papszTLOpts);

    return papszOpts;
};
}
%clear char **;

%apply (const char *utf8_string) { (const char* pszPathPrefix) };
%apply Pointer NONNULL {const char * pszPathPrefix};
void VSISetPathSpecificOption( const char* pszPathPrefix, const char * pszKey, const char * pszValue );

%inline {
void wrapper_VSISetCredential( const char* pszPathPrefix, const char * pszKey, const char * pszValue )
{
    VSISetPathSpecificOption(pszPathPrefix, pszKey, pszValue);
}

const char *wrapper_VSIGetCredential( const char* pszPathPrefix, const char * pszKey, const char * pszDefault = NULL )
{
    return VSIGetPathSpecificOption( pszPathPrefix, pszKey, pszDefault );
}

const char *wrapper_VSIGetPathSpecificOption( const char* pszPathPrefix, const char * pszKey, const char * pszDefault = NULL )
{
    return VSIGetPathSpecificOption( pszPathPrefix, pszKey, pszDefault );
}
}

%clear const char * pszPathPrefix;
%clear const char * pszKey;
#if defined(SWIGCSHARP)
%clear (const char* pszValue), (const char* pszDefault);
#endif


%inline {
void wrapper_VSIClearCredentials(const char * pszPathPrefix = NULL)
{
    VSIClearPathSpecificOptions( pszPathPrefix );
}
void wrapper_VSIClearPathSpecificOptions(const char * pszPathPrefix = NULL)
{
    VSIClearPathSpecificOptions( pszPathPrefix );
}
}

/* Provide hooks to hex encoding methods */
#if defined(SWIGJAVA)
%apply (int nLen, unsigned char *pBuf ) {( int nBytes, const GByte *pabyData )};
retStringAndCPLFree* CPLBinaryToHex( int nBytes, const GByte *pabyData );
%clear ( int nBytes, const GByte *pabyData );
#elif defined(SWIGCSHARP)
retStringAndCPLFree* CPLBinaryToHex( int nBytes, const GByte *pabyData );
#elif defined(SWIGPYTHON)
%apply (int nLen, char *pBuf) {( int nBytes, const GByte *pabyData )};
retStringAndCPLFree* CPLBinaryToHex( int nBytes, const GByte *pabyData );
%clear ( int nBytes, const GByte *pabyData );
#else
/* FIXME : wrong typemap. The string should be freed */
char * CPLBinaryToHex( int nBytes, const GByte *pabyData );
#endif

#ifdef SWIGJAVA
%apply (GByte* outBytes) {GByte*};
#endif
GByte *CPLHexToBinary( const char *pszHex, int *pnBytes );
#ifdef SWIGJAVA
%clear GByte*;
#endif

%apply Pointer NONNULL {const char * pszFilename};


#if defined(SWIGPYTHON) || defined(SWIGCSHARP)
#if defined(SWIGPYTHON)

%apply (GIntBig nLen, char *pBuf) {( GIntBig nBytes, const char *pabyData )};
#elif defined(SWIGCSHARP)
%apply (void *buffer_ptr) { const char *pabyData };
#endif
%inline {
VSI_RETVAL wrapper_VSIFileFromMemBuffer( const char* path, GIntBig nBytes, const char *pabyData)
{
    const size_t nSize = static_cast<size_t>(nBytes);
    void* pabyDataDup = VSIMalloc(nSize);
    if (pabyDataDup == NULL)
            return -1;
    memcpy(pabyDataDup, pabyData, nSize);
    VSILFILE *fp = VSIFileFromMemBuffer(path, (GByte*) pabyDataDup, nSize, TRUE);

    if (fp == NULL) {
        VSIFree(pabyDataDup);
        return -1;
    } else {
        VSIFCloseL(fp);
        return 0;
    }
}
}
#if defined(SWIGPYTHON)
%clear ( GIntBig nBytes, const char *pabyData );
#elif defined(SWIGCSHARP)
%csmethodmodifiers VSIFileFromMemBuffer "private";
%inline {
 VSILFILE *VSIFileFromMemBuffer(const char *path, GByte *pabyData, GUIntBig nDataLength, int bTakeOwnership);
}
%clear (const char *pabyData);
#endif
#else
#if defined(SWIGJAVA)
%apply (int nLen, unsigned char *pBuf ) {( int nBytes, const GByte *pabyData )};
#endif
%inline {
VSI_RETVAL wrapper_VSIFileFromMemBuffer( const char* path, int nBytes, const GByte *pabyData)
{
    GByte* pabyDataDup = (GByte*)VSIMalloc(nBytes);
    if (pabyDataDup == NULL)
            return -1;
    memcpy(pabyDataDup, pabyData, nBytes);
    VSILFILE *fp = VSIFileFromMemBuffer(path, (GByte*) pabyDataDup, nBytes, TRUE);

    if (fp == NULL) {
        VSIFree(pabyDataDup);
        return -1;
    } else {
        VSIFCloseL(fp);
        return 0;
    }
}

}
#if defined(SWIGJAVA)
%clear ( int nBytes, const GByte *pabyData );
#endif
#endif

VSI_RETVAL VSIUnlink(const char * path );

%rename (UnlinkBatch) wrapper_VSIUnlinkBatch;
%apply (char **options) {char ** files};
%inline {
bool wrapper_VSIUnlinkBatch(char** files)
{
    int* success = VSIUnlinkBatch(files);
    if( !success )
        return false;
    int bRet = true;
    for( int i = 0; files && files[i]; i++ )
    {
        if( !success[i] ) {
            bRet = false;
            break;
        }
    }
    VSIFree(success);
    return bRet;
}
}
%clear (char **files);

/* Thread support is necessary for binding languages with threaded GC */
/* even if the user doesn't explicitly use threads */
%inline {
int wrapper_HasThreadSupport()
{
    return strcmp(CPLGetThreadingModel(), "stub") != 0;
}
}

%rename (GetCurrentThreadCount) CPLGetCurrentThreadCount();
int CPLGetCurrentThreadCount();

VSI_RETVAL VSIMkdir(const char *path, int mode );
VSI_RETVAL VSIRmdir(const char *path );

VSI_RETVAL VSIMkdirRecursive(const char *path, int mode );
VSI_RETVAL VSIRmdirRecursive(const char *path );

%apply Pointer NONNULL { const char* old_path };
%apply Pointer NONNULL { const char* new_path };
%apply (const char* utf8_string) {(const char* old_path)};
%apply (const char* utf8_string) {(const char* new_path)};
VSI_RETVAL VSIRename(const char * old_path, const char *new_path );
#if !defined(SWIGJAVA)
%feature( "kwargs" ) wrapper_VSIMove;
#endif
%inline {
VSI_RETVAL wrapper_VSIMove(const char * old_path, const char *new_path, char** options = NULL,
                           GDALProgressFunc callback=NULL,
                           void* callback_data=NULL)
{
    return VSIMove(old_path, new_path, options, callback, callback_data);
}
}
%clear (const char* old_path);
%clear (const char* new_path);

#if defined(SWIGPYTHON)
%rename (Sync) wrapper_VSISync;

%apply Pointer NONNULL { const char* pszSource };
%apply Pointer NONNULL { const char* pszTarget };
%apply (const char* utf8_string) {(const char* pszSource), (const char* pszTarget)};
%feature( "kwargs" ) wrapper_VSISync;

%inline {
bool wrapper_VSISync(const char* pszSource,
                     const char* pszTarget,
                     char** options = NULL,
                     GDALProgressFunc callback=NULL,
                     void* callback_data=NULL)
{
    return VSISync( pszSource, pszTarget, options, callback, callback_data, nullptr );
}
}

%clear (const char* pszSource);
%clear (const char* pszTarget);

bool VSIAbortPendingUploads(const char *path );

#endif

%rename (CopyFile) wrapper_VSICopyFile;
%apply (const char* utf8_string) {(const char* pszSource), (const char* pszTarget)};
%apply Pointer NONNULL { const char* pszTarget };

#if defined(SWIGPYTHON)
%feature( "kwargs" ) wrapper_VSICopyFile;
#endif

// a NULL pszSource is acceptable for CopyFile (when fpSource != NULL, which
// is checked at the C++ level)
%inline {
int wrapper_VSICopyFile(const char* pszSource,
                        const char* pszTarget,
                        VSILFILE* fpSource = NULL,
                        GIntBig nSourceSize = -1,
                        char** options = NULL,
                        GDALProgressFunc callback=NULL,
                        void* callback_data=NULL)
{
    return VSICopyFile(
        pszSource, pszTarget, fpSource,
        nSourceSize < 0 ? static_cast<vsi_l_offset>(-1) : static_cast<vsi_l_offset>(nSourceSize),
        options, callback, callback_data );
}
}

%apply Pointer NONNULL { const char* pszSource };

#if defined(SWIGPYTHON)
%inline {
void CopyFileRestartable(const char* pszSource,
                         const char* pszTarget,
                         const char* pszInputPayload,
                         int* pnRetCode,
                         char** ppszOutputPayload,
                         char** options = NULL,
                         GDALProgressFunc callback=NULL,
                         void* callback_data=NULL)
{
    *pnRetCode = VSICopyFileRestartable(pszSource, pszTarget, pszInputPayload,
                                        ppszOutputPayload, options, callback,
                                        callback_data);
}
}
#endif

%rename (MoveFile) wrapper_MoveFile;
%inline {
int wrapper_MoveFile(const char* pszSource, const char* pszTarget)
{
    return CPLMoveFile(pszTarget, pszSource);
}
}

%clear (const char* pszSource);
%clear (const char* pszTarget);

const char* VSIGetActualURL(const char * path);

%inline {
retStringAndCPLFree* wrapper_VSIGetSignedURL(const char * path, char** options = NULL )
{
    return VSIGetSignedURL( path, options );
}
}

%apply (char **CSL) {char **};
char** VSIGetFileSystemsPrefixes();
%clear char **;

const char* VSIGetFileSystemOptions(const char * path);

/*
   We do not bother renaming the VSI*L api as this wrapping is not
   considered "official", or available for use by application code.
   It is just for some testing stuff.
*/

#if !defined(SWIGJAVA)

#if !defined(SWIGCSHARP)
class VSILFILE
{
    private:
        VSILFILE();
        ~VSILFILE();
};
#endif

#if defined(SWIGPYTHON)

%{
typedef struct
{
  int     mode;
  GIntBig size;
  GIntBig mtime;
} StatBuf;
%}

#define VSI_STAT_EXISTS_FLAG    0x1
#define VSI_STAT_NATURE_FLAG    0x2
#define VSI_STAT_SIZE_FLAG      0x4
#define VSI_STAT_SET_ERROR_FLAG 0x8
#define VSI_STAT_CACHE_ONLY     0x10

struct StatBuf
{
%immutable;
  int         mode;
  GIntBig     size;
  GIntBig     mtime;
%mutable;

%extend {
  StatBuf( StatBuf *psStatBuf ) {
    StatBuf *self = (StatBuf*) CPLMalloc( sizeof( StatBuf ) );
    self->mode = psStatBuf->mode;
    self->size = psStatBuf->size;
    self->mtime = psStatBuf->mtime;
    return self;
  }

  ~StatBuf() {
    CPLFree(self);
  }

  int IsDirectory()
  {
     return (self->mode & S_IFDIR) != 0;
  }

} /* extend */
} /* StatBuf */ ;

%rename (VSIStatL) wrapper_VSIStatL;
%inline {
int wrapper_VSIStatL( const char * path, StatBuf *psStatBufOut, int nFlags = 0 )
{
    VSIStatBufL sStat;
    memset(&sStat, 0, sizeof(sStat));
    memset(psStatBufOut, 0, sizeof(StatBuf));
    int nRet = VSIStatExL(path, &sStat, nFlags);
    psStatBufOut->mode = sStat.st_mode;
    psStatBufOut->size = (GIntBig)sStat.st_size;
    psStatBufOut->mtime = (GIntBig)sStat.st_mtime;
    return nRet;
}
}

#endif

%apply (char **dictAndCSLDestroy) { char ** };
%apply (char **options) { char ** options };
#if defined(SWIGPYTHON)
%rename (GetFileMetadata) VSIGetFileMetadata;
char** VSIGetFileMetadata( const char *path, const char* domain,
                           char** options = NULL );
#elif defined(SWIGCSHARP)
%rename (GetFileMetadata) wrapper_VSIGetFileMetadata;
%inline {
  char** wrapper_VSIGetFileMetadata( const char *path, const char* domain,
                                     char** options = NULL ) {
    return VSIGetFileMetadata(path, domain, options);
  }
}
#endif
%clear char **;

%apply (char **dict) { char ** metadata };
#if defined(SWIGPYTHON)
%rename (SetFileMetadata) VSISetFileMetadata;
bool VSISetFileMetadata( const char * path,
                         char** metadata,
                         const char* domain,
                         char** options = NULL );
#elif defined(SWIGCSHARP)
%rename (SetFileMetadata) wrapper_VSISetFileMetadata;
%inline {
  bool wrapper_VSISetFileMetadata( const char * path,
                                   char** metadata,
                                   const char* domain,
                                   char** options = NULL ) {
    return VSISetFileMetadata(path, metadata, domain, options);
  }
}
#endif
%clear char **;

#ifdef SWIGPYTHON

%exception wrapper_VSIFOpenL {
    const int bLocalUseExceptions = GetUseExceptions();
    if ( bLocalUseExceptions ) {
        pushErrorHandler();
    }
    $action
    if ( bLocalUseExceptions ) {
        popErrorHandler();
    }
%#ifndef SED_HACKS
    if( result == NULL && bLocalUseExceptions ) {
      CPLErr eclass = CPLGetLastErrorType();
      if ( eclass == CE_Failure || eclass == CE_Fatal ) {
        SWIG_exception( SWIG_RuntimeError, CPLGetLastErrorMsg() );
      }
    }
%#endif
    if( result != NULL && bLocalUseExceptions ) {
%#ifdef SED_HACKS
        CPLErr eclass = CPLGetLastErrorType();
        if( eclass == CE_Failure )
        {
            VSIFCloseL(result);
            result = NULL;
        }
%#endif
    }
}
%exception wrapper_VSIFOpenExL {
    const int bLocalUseExceptions = GetUseExceptions();
    if ( bLocalUseExceptions ) {
        pushErrorHandler();
    }
    $action
    if ( bLocalUseExceptions ) {
        popErrorHandler();
    }
%#ifndef SED_HACKS
    if( result == NULL && bLocalUseExceptions ) {
      CPLErr eclass = CPLGetLastErrorType();
      if ( eclass == CE_Failure || eclass == CE_Fatal ) {
        SWIG_exception( SWIG_RuntimeError, CPLGetLastErrorMsg() );
      }
    }
%#endif
    if( result != NULL && bLocalUseExceptions ) {
%#ifdef SED_HACKS
        CPLErr eclass = CPLGetLastErrorType();
        if( eclass == CE_Failure )
        {
            VSIFCloseL(result);
            result = NULL;
        }
%#endif
    }
}

#endif

%apply Pointer NONNULL {VSILFILE* fp};

%rename (VSIFOpenL) wrapper_VSIFOpenL;
%inline %{
VSILFILE   *wrapper_VSIFOpenL( const char *path, const char *pszMode )
{
    if (!pszMode) /* would lead to segfault */
        pszMode = "r";
    return VSIFOpenL( path, pszMode );
}
%}

%rename (VSIFOpenExL) wrapper_VSIFOpenExL;
%apply (char **dict) { char ** };
%inline %{
VSILFILE   *wrapper_VSIFOpenExL( const char *path, const char *pszMode, int bSetError = FALSE, char** options = NULL )
{
    if (!pszMode) /* would lead to segfault */
        pszMode = "r";
    return VSIFOpenEx2L( path, pszMode, bSetError, options );
}
%}
%clear char **;

int VSIFEofL( VSILFILE* fp );
int VSIFErrorL( VSILFILE* fp );
void VSIFClearErrL( VSILFILE* fp );
int VSIFFlushL( VSILFILE* fp );

VSI_RETVAL VSIFCloseL( VSILFILE* fp );

// Wrap VSIFSeekL to allow negative offsets
%rename (VSIFSeekL) wrapper_VSIFSeekL;
%inline {
#if defined(SWIGPYTHON)
int wrapper_VSIFSeekL( VSILFILE* fp, GIntBig offset, int whence) {
#elif defined(SWIGCSHARP)
VSI_RETVAL wrapper_VSIFSeekL( VSILFILE* fp, GIntBig offset, int whence) {
#endif
if (offset < 0) {
    switch (whence) {
        case SEEK_END: VSIFSeekL(fp, 0, SEEK_END);
        case SEEK_CUR:
            offset = VSIFTellL(fp) + offset;
            whence = SEEK_SET;
            break;
        default:
            VSIError(VSIE_FileError, "Cannot use negative offset with SEEK_SET");
            return -1;
    }
}

return VSIFSeekL(fp, (vsi_l_offset)offset, whence);
}
}

#if defined(SWIGCSHARP)
%rename (VSIStatExL) wrapper_VSIStatExL;
%apply (long long *OUTPUT) { (GIntBig *size) };
%apply (int *OUTPUT) { (unsigned short *mode) };
%inline {
bool wrapper_VSIStatExL( const char * pszFilename, GIntBig *size, unsigned short *mode, int nFlags = 0 ) {
  VSIStatBufL stats{};
  int result = VSIStatExL(pszFilename, &stats, nFlags);
  *size = static_cast<GIntBig>(stats.st_size);
  *mode = stats.st_mode;
  return result == 0;
}
}
%clear (GIntBig *size), (unsigned short *mode);
#endif

#if defined(SWIGPYTHON)
GIntBig    VSIFTellL( VSILFILE* fp );
int     VSIFTruncateL( VSILFILE* fp, GIntBig length );

int     VSISupportsSparseFiles( const char* path );

#define VSI_RANGE_STATUS_UNKNOWN    0
#define VSI_RANGE_STATUS_DATA       1
#define VSI_RANGE_STATUS_HOLE       2

int     VSIFGetRangeStatusL( VSILFILE* fp, GIntBig offset, GIntBig length );
#elif defined(SWIGCSHARP)
GIntBig VSIFTellL( VSILFILE* fp );
VSI_RETVAL VSIFTruncateL( VSILFILE* fp, GIntBig length );
#endif

#if defined(SWIGPYTHON)
%rename (VSIFWriteL) wrapper_VSIFWriteL;
%inline {
int wrapper_VSIFWriteL( int nLen, char *pBuf, int size, int memb, VSILFILE* fp)
{
    if (nLen < static_cast<GIntBig>(size) * memb)
    {
        CPLError(CE_Failure, CPLE_AppDefined, "Inconsistent buffer size with 'size' and 'memb' values");
        return 0;
    }
    return static_cast<int>(VSIFWriteL(pBuf, size, memb, fp));
}
}
#elif defined(SWIGCSHARP)
%apply (void *buffer_ptr) { (void *pBuffer) };
%apply (size_t native_size) { (size_t nSize), (size_t nCount), (size_t VSIFWriteL), (size_t VSIFReadL)};
size_t VSIFWriteL( const void *pBuffer, size_t nSize, size_t nCount, VSILFILE *fp );
size_t VSIFReadL (       void *pBuffer, size_t nSize, size_t nCount, VSILFILE *fp );
%clear (void *pBuffer), (size_t nSize), (size_t nCount), (size_t VSIFWriteL), (size_t VSIFReadL);
#endif

/* VSIFReadL() handled specially in python/gdal_python.i */

const char* CPLReadLineL(VSILFILE* fp);

void VSINetworkStatsReset();
#if defined(SWIGPYTHON)
retStringAndCPLFree* VSINetworkStatsGetAsSerializedJSON( char** options = NULL );
#elif defined(SWIGCSHARP)
%rename (NetworkStatsGetAsSerializedJSON) wrapper_VSINetworkStatsGetAsSerializedJSON;
%inline {
retStringAndCPLFree* wrapper_VSINetworkStatsGetAsSerializedJSON( char** options = NULL ) {
    return VSINetworkStatsGetAsSerializedJSON(options);
  }
}
#endif

#endif /* !defined(SWIGJAVA) */

%apply (char **CSL) {char **};
%rename (ParseCommandLine) CSLParseCommandLine;
char **CSLParseCommandLine( const char * path );
%clear char **;

%rename (GetNumCPUs) CPLGetNumCPUs;
int CPLGetNumCPUs();

%rename (GetUsablePhysicalRAM) CPLGetUsablePhysicalRAM;
GIntBig CPLGetUsablePhysicalRAM();

#if defined(SWIGPYTHON)

%apply Pointer NONNULL {const char *pszFilename};
%apply Pointer NONNULL {const char *pszUploadId};

%inline {
void MultipartUploadGetCapabilities(
    const char *pszFilename, int* pnRetCode, int *pbNonSequentialUploadSupported,
    int *pbParallelUploadSupported, int *pbSupportsAbort, size_t *pnMinPartSize,
    size_t *pnMaxPartSize, int *pnMaxPartCount)
{
    *pnRetCode = VSIMultipartUploadGetCapabilities(pszFilename,
                        pbNonSequentialUploadSupported,
                        pbParallelUploadSupported,
                        pbSupportsAbort,
                        pnMinPartSize,
                        pnMaxPartSize,
                        pnMaxPartCount);
}
}

%inline {
retStringAndCPLFree* MultipartUploadStart(const char *pszFilename, char** options = NULL)
{
    return VSIMultipartUploadStart(pszFilename, options);
}
}

%apply (size_t nLen, char *pBuf ) { (size_t nDataLength, const char *pData)};

%inline {
retStringAndCPLFree* MultipartUploadAddPart(const char *pszFilename,
                             const char *pszUploadId,
                             int nPartNumber,
                             GUIntBig nFileOffset,
                             size_t nDataLength, const char *pData,
                             char** options = NULL)
{
    return VSIMultipartUploadAddPart(pszFilename, pszUploadId,
                                     nPartNumber, nFileOffset,
                                     pData, nDataLength,
                                     options);
}
}

%apply (char **dict) { char ** partIds };

%inline {
bool MultipartUploadEnd(const char *pszFilename,
                        const char *pszUploadId,
                        char** partIds,
                        GUIntBig nTotalSize,
                        char** options = NULL)

{
    return VSIMultipartUploadEnd(pszFilename, pszUploadId,
                                 CSLCount(partIds), partIds,
                                 nTotalSize,
                                 options);
}
}

%clear (char ** partIds);

%inline {
bool MultipartUploadAbort(const char *pszFilename,
                          const char *pszUploadId,
                          char** options = NULL)
{
    return VSIMultipartUploadAbort(pszFilename, pszUploadId, options);
}
}

%clear const char *pszFilename;
%clear const char *pszUploadId;
%clear (size_t nDataLength, const void *pData);

#endif

