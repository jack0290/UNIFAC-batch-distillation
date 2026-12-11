#include "main.h"
#include "list.h"
#include "unifac.h"
#include "ui.h"

#include <commctrl.h>
#include <gdiplus.h>
using namespace Gdiplus;

#pragma comment(lib, "comctl32.lib")
#pragma comment (lib,"Gdiplus.lib")

#if SUPPRESS_WARNINGS
#pragma warning( disable : 4047 )		// 'DWORD' differs in levels of indirection from 'BYTE *'
#pragma warning( disable : 4244 )		// '=': conversion from 'INT' to 'CHAR', possible loss of data
#pragma warning( disable : 4706 )		// assignment within conditional expression
#endif

/// globals
InsulatedGlobalMainData gMain;

LPVOID 	memalloc  ( SIZE_T dwBytes );
LPVOID	memrealloc( SIZE_T dwBytes, LPVOID lpMem, SIZE_T dwOldBytes );
BOOL 	memfree   ( SIZE_T dwBytes, LPVOID lpMem );

static VOID Shutdown( BOOL error, LPCTCHAR pmsg = NULL );
INT WINAPI wWinMain( HINSTANCE _hInstance, HINSTANCE hPrevInstance, LPWSTR lpCmdLine, INT iCmdShow );

LPVOID memalloc( SIZE_T dwBytes ) {
	Assert( !( dwBytes & ( 1<<31 ) ) );
	Assert( dwBytes > 0 );

#if USE_ALLOCATOR
	DWORD dwFlags = 0; // HEAP_NO_SERIALIZE | HEAP_ZERO_MEMORY;
#else
	DWORD dwFlags = 0; // HEAP_NO_SERIALIZE;
#endif

	// leaving threading compatibility on - for now.
	// eventually switch to the game's allocator
	LPVOID result = HeapAlloc( gMain.hHeap, dwFlags, dwBytes );
	Assert( result );

#if USE_ASSERT
	// mark uninitialized.
	if( result )
		memset( result, 0xCC, dwBytes );
#endif

	return result;
}

LPVOID memrealloc( SIZE_T dwBytes, LPVOID lpMem, SIZE_T dwOldBytes ) {
	Assert( !( dwOldBytes & ( 1<<31 ) ) );
	Assert( !( dwBytes & ( 1<<31 ) ) );
	Assert( dwOldBytes > 0 );
	Assert( dwBytes > 0 );

	AssertOnlyParameter( dwOldBytes );

#if USE_ALLOCATOR
	DWORD dwFlags = HEAP_REALLOC_IN_PLACE_ONLY; // | HEAP_ZERO_MEMORY | HEAP_NO_SERIALIZE;
#else
	DWORD dwFlags = HEAP_REALLOC_IN_PLACE_ONLY; // | HEAP_NO_SERIALIZE;
#endif

												// leaving threading compatibility on - for now.
												// eventually switch to the game's allocator
	LPVOID result = HeapReAlloc( gMain.hHeap, dwFlags, lpMem, dwBytes );
	Assert( !result || result == lpMem );

#if USE_ASSERT
	// mark new memory uninitialized.
	if( result && dwBytes > dwOldBytes )
		memset( ( BYTE* )result + dwOldBytes, 0xCC, dwBytes-dwOldBytes );
#endif

	return result;
}

BOOL memfree( SIZE_T dwBytes, LPVOID lpMem ) {
	Assert( !( dwBytes & ( 1<<31 ) ) );
	Assert( dwBytes > 0 || !lpMem );

	AssertOnlyParameter( dwBytes );

	// bail.
	if( !lpMem )
		return TRUE;

#if USE_ALLOCATOR
	DWORD dwFlags = 0; // HEAP_NO_SERIALIZE;
#else
	DWORD dwFlags = 0; // HEAP_NO_SERIALIZE;
#endif

	BOOL result = HeapFree( gMain.hHeap, dwFlags, lpMem );
	Assert( result );

	return result;
}

VOID ErrorBox( LPCTCHAR pmsg ) {

	if( pmsg == NULL ) {
		if( gMain.pErrorMsg != NULL )
			pmsg = gMain.pErrorMsg;
		else pmsg = TEXT( "Unknown error" );
	}

	MessageBox( NULL, pmsg, TEXT( "Error" ), MB_OK | MB_ICONERROR );
}

/// file only
static VOID Shutdown( BOOL error, LPCTCHAR pmsg ) {
	if( error ) {
		ErrorBox( pmsg );
	}

	UI_Shutdown( );
	UNIFAC_Shutdown( );

	GdiplusShutdown( gMain.GDIPlusToken );
}

/*
	Entry point from MSDN example
*/
INT WINAPI wWinMain(HINSTANCE _hInstance, HINSTANCE hPrevInstance, LPWSTR lpCmdLine, INT iCmdShow) {
	UNREFERENCED_PARAMETER( hPrevInstance );
	UNREFERENCED_PARAMETER( lpCmdLine );

	gMain.hParentWnd		= NULL;
	gMain.hInstanceApp	= _hInstance;
	gMain.hHeap			= GetProcessHeap( );
	
	MSG                 msg;
	WNDCLASS            wndClass;
	GdiplusStartupInput gdiplusStartupInput;		// default constructed

	// early exits
	if( SetProcessDPIAware( ) == 0 ) {
		ErrorBox( TEXT( "DPI error" ) );
		return 0;
	}
	if( GdiplusStartup( &gMain.GDIPlusToken, &gdiplusStartupInput, NULL) != Status::Ok ) {
		ErrorBox( TEXT( "GDI error" ) );
		return 0;
	}

	UNIFAC_Entry( );
	UI_Entry( );

	// once down here, all resource pointers must be either valid or null

	wndClass.style          = CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW;
	wndClass.lpfnWndProc    = UI_WndProc;		// let UI handle all messages
	wndClass.cbClsExtra     = 0;
	wndClass.cbWndExtra     = 0;
	wndClass.hInstance      = gMain.hInstanceApp;
	wndClass.hIcon          = LoadIcon(NULL, IDI_APPLICATION);
	wndClass.hCursor        = LoadCursor(NULL, IDC_ARROW);
	wndClass.hbrBackground  = NULL; // (HBRUSH)GetStockObject(WHITE_BRUSH);
	wndClass.lpszMenuName   = NULL;
	wndClass.lpszClassName  = TEXT("UNIFAC");

	RegisterClass(&wndClass);

	gMain.hParentWnd = CreateWindow(
		wndClass.lpszClassName,   // window class name
		TEXT("UNIFAC batch distillation"),  // window caption
		WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,      // window style
		CW_USEDEFAULT,            // initial x position
		CW_USEDEFAULT,            // initial y position
		CW_USEDEFAULT,            // initial x size (smaller than the minimum we specify)
		CW_USEDEFAULT,            // initial y size
		NULL,                     // parent window handle
		NULL,                     // window menu handle
		gMain.hInstanceApp,		  // program instance handle
		NULL);                    // creation parameters

	BOOL error = TRUE;
	BOOL noerror = FALSE;

	if( !UNIFAC_Create( ) || !UI_Create( ) ) {
		Shutdown( error );
		return 0;
	}

	// now all initialisation is done, launch the simulation thread
	if( !UNIFAC_LaunchSimulationThread( ) ) {
		Shutdown( error );
		return 0;
	}

	ShowWindow(gMain.hParentWnd, iCmdShow);
	UpdateWindow(gMain.hParentWnd);

	while(GetMessage(&msg, NULL, 0, 0))
	{
		TranslateMessage(&msg);
		DispatchMessage(&msg);
	}

	Shutdown( noerror );
	return msg.wParam;
}