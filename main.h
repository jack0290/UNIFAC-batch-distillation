#ifndef MAIN_H
#define MAIN_H
#define NOMINMAX

#include <windows.h>
#include <stdio.h>
#include <tlhelp32.h>
#include <assert.h>
#include <math.h>
#include <float.h>
#include <stdlib.h>
#include <tchar.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
	Declarations
*/
#ifdef _DEBUG
#define USE_ASSERT		TRUE		// for assertions that are otherwise wasteful computation.

#define DebugOnlyParameter( Parameter )
#define ReleaseOnlyParameter( Parameter )	UNREFERENCED_PARAMETER( Parameter )
#else
#define DebugOnlyParameter( Parameter )		UNREFERENCED_PARAMETER( Parameter )
#define ReleaseOnlyParameter( Parameter )	
#endif

#ifdef USE_ASSERT
#define AssertOnlyParameter( Parameter )
#else
#define AssertOnlyParameter( Parameter )	UNREFERENCED_PARAMETER( Parameter )
#endif

#ifdef _MSC_VER
#define stackalloc( ... ) 	_alloca( __VA_ARGS__ )
#define stackfree( ... ) 	( VOID )( __VA_ARGS__ )
#define debugbreak			__debugbreak
#define cacheline			__declspec( align( 64 ) )

#define SUPPRESS_WARNINGS	TRUE
#else
#error compiler not supported
#endif

#ifdef USE_ASSERT
#define Assert( ... ) assert( __VA_ARGS__ )
#else
#define Assert( ... )
#endif

#ifdef UNICODE
	typedef _NullNull_terminated_ WCHAR* LPTCHAR;
	typedef _NullNull_terminated_ CONST WCHAR* LPCTCHAR;
#else
	typedef _NullNull_terminated_ CHAR* LPTCHAR;
	typedef _NullNull_terminated_ CONST CHAR* LPCTCHAR;
#endif

// changed from macros.
extern LPVOID 	memalloc  ( SIZE_T dwBytes );
extern LPVOID	memrealloc( SIZE_T dwBytes, LPVOID lpMem, SIZE_T dwOldBytes );
extern BOOL 	memfree   ( SIZE_T dwBytes, LPVOID lpMem );
extern VOID		ErrorBox  ( LPCTCHAR pmsg );

#define ln logf

// start member is copied, end member is the start of the padding
#define CopyInternalBlockNoPadding( RHS, StructName, StartMemberIncluded, EndMemberExcluded )		\
	memcpy( this, &RHS, offsetof( StructName, EndMemberExcluded ) - offsetof( StructName, StartMemberIncluded ) )

#define CopyTerminalBlockNoPadding( RHS, StructName, EndMemberExcluded )							\
	memcpy( this, &RHS, offsetof( StructName, EndMemberExcluded ) )						// avoid copying around any padding, e.g. to prevent false sharing

extern HWND			hParentWnd;
extern HINSTANCE	hInstanceApp;
extern HANDLE		hHeap;
extern LPCTCHAR		pErrorMsg;
extern ULONG_PTR	GDIPlusToken;

/*
	Function declarations
*/

#ifdef __cplusplus
}
#endif

#endif