#ifndef UI_H
#define UI_H
#include "main.h"
#include "list.h"
#include "unifac.h"				// MissingInteraction

typedef enum {
	IDEAL_SIM_T,				// temperature against total wt% distilled	
	IDEAL_SIM_COI_XWT,			// component of interest wt% in remaining liquid against total wt% distilled
	IDEAL_SIM_COI_YWT,			// component of interest wt% in vapour against total wt% distilled
	IDEAL_SIM_COI_RECOVERY,		// component of interest recovery wt% in distillate against total wt% distilled
	IDEAL_SIM_COI_DSTLWT,		// component of interest wt% in combined distillate against total wt% distilled

	IDEAL_VLE_T_Xa,				// temperature against x mol% in the liquid
	IDEAL_VLE_T_Xb,				// not used for ideal solution
	IDEAL_VLE_T_Ya,				// 
	IDEAL_VLE_T_Yb,				// likewise - needed because the line count for different thermo models must be the same
	IDEAL_START		= IDEAL_SIM_T,
	IDEAL_END		= IDEAL_VLE_T_Yb,

	UNIFAC_SIM_T,				// all the same as above, using non-ideal solution in liquid, ideal gas in vapour
	UNIFAC_SIM_COI_XWT,			// 
	UNIFAC_SIM_COI_YWT,			// 
	UNIFAC_SIM_COI_RECOVERY,	//
	UNIFAC_SIM_COI_DSTLWT,		//

	UNIFAC_VLE_T_Xa,			// phase alpha
	UNIFAC_VLE_T_Xb,			//
	UNIFAC_VLE_T_Ya,			//
	UNIFAC_VLE_T_Yb,			//
	UNIFAC_START	= UNIFAC_SIM_T,
	UNIFAC_END		= UNIFAC_VLE_T_Yb,

	LINE_DISTILLATION_COUNT = ( 1+IDEAL_SIM_COI_DSTLWT - IDEAL_SIM_T ) + ( 1+UNIFAC_SIM_COI_DSTLWT - UNIFAC_SIM_T ),
	LINE_VLE_COUNT			= ( 1+IDEAL_VLE_T_Yb - IDEAL_VLE_T_Xa ) + ( 1+UNIFAC_VLE_T_Yb - UNIFAC_VLE_T_Xa ),
	LINE_COMPLEMENT			= LINE_DISTILLATION_COUNT + LINE_VLE_COUNT,
	
	NUM_THERMO_MODELS		= 2		// ideal, UNIFAC
} LineID;

typedef struct {
	LineID id;				// 
	UINT renderSlot;		//
	List points;			// PointF
	BOOL altYAxis;			//
	FLOAT minYVal, maxYVal;	// for computing the graphing axis

	BOOL inUse;				// 
	UINT simCounter;		
	// used by the simulation thread to clear old computations.
	// it is redundant with the check for ReqSimulation != LocalSimulation
	// however, having this seperate means we can try at different points in time to invalidate

	BYTE pad[ 64 ];			// false sharing
} GraphLine;

typedef struct {
	FLOAT rawMin, rawMax;
	FLOAT cacheRawMin, cacheRawMax;

	LPCWSTR label;
	FLOAT smin, step;	// salted values
} GraphAxis;

typedef struct {
	GraphAxis x,y,altY;	//
	List lines;			// GraphLine*; fixed size, lines have a fixed position in the list so overlaying is always consistent
	MissingInteraction rmissing[ MAX_MISSING_INTERACTIONS ];
	UINT rnumMissing;
	SRWLOCK lock;		// only locks the lines list
} GraphPaper;

/// threaded
typedef struct {
	BYTE	   pad0[ cacheline ];
	GraphPaper Distillation;
	BYTE	   pad1[ cacheline ];	// simulation thread can lock one of these and write results while rendering thread adjusts scales of the other
	GraphPaper VLE;
} InsulatedGlobalUIData;

extern InsulatedGlobalUIData gUI;

extern UINT GraphIDToRenderSlot( LineID id );
extern LRESULT CALLBACK UI_WndProc( HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam );

extern VOID UI_Entry( );
extern BOOL UI_Create( );
extern VOID UI_Shutdown( );
extern VOID UI_QueuePaint( );

#endif