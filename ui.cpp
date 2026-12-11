#include "ui.h"
#include "unifac.h"

#include <commctrl.h>
#include <gdiplus.h>
using namespace Gdiplus;

#if SUPPRESS_WARNINGS
#pragma warning( disable : 4244 )		// '=': conversion from 'double' to 'FLOAT', possible loss of data
#pragma warning( disable : 4389 )		// '==': signed/unsigned mismatch
#pragma warning( disable : 4018 )		// '<': signed/unsigned mismatch
#pragma warning( disable : 4267 )		// 'initializing': conversion from 'size_t' to 'UINT', possible loss of data
#pragma warning( disable : 4312 )		// 'type cast': conversion from 'INT' to 'HMENU' of greater size
#endif

/// globals
InsulatedGlobalUIData gUI;

/// file-only
typedef enum {
	UI_DROPDOWN,
	UI_EDIT,
	UI_SPIN_ARROWS,
	UI_CHECKBOX,
	UI_BUTTON
} UIElementType;

typedef struct {
	HWND hwnd;
	INT message_id;
	INT x,y,w,h;
	UIElementType type;
	INT custom_data;
} UIElement;

typedef struct {
	UINT startIndex, count;
	BOOL renderOnAltYAxis;
	Pen* pen;
} LineRenderData;

#define REDUNDANT_PRINTS 1		// a couple of places queue a simulation and a print. the print is redundant but increases responsiveness

#define AssignGDIResource( GDIType, StaticPtr, ... )					\
	StaticPtr = new GDIType( __VA_ARGS__ );								\
	ListPushBack( &vars.GDIResources, 32, LIST_PRIORITY_BACK, &StaticPtr )

#define InitGDIResource( GDIType, StaticPtr, ... )						\
	AssignGDIResource( GDIType, StaticPtr, __VA_ARGS__ );				\
	if( StaticPtr->GetLastStatus( ) != Status::Ok )						\
		return FALSE

static RequestedComputation CalcNextReqCompute( );
static BOOL CreateUIElement( UIElement* element, UIElementType type, INT x, INT y, INT w, INT h, LPCTCHAR optWindowText );
static VOID SaltGraphBounds( GraphAxis* axis, FLOAT denoms );
static VOID InitGraphBounds( GraphAxis* axis, LPCWSTR label, FLOAT rawMin, FLOAT rawMax );

static VOID DrawAxisArrow( CONST Brush* brush, CONST PointF* point, FLOAT size, BOOL horizontal );
static VOID DrawGraphPaper( PointF* informationPoint );
static VOID DrawLegendItem( LPCWSTR text, UIElement* uibase, CONST Pen* linePen, PointF* colorPosL, PointF* colorPosR, PointF* textPos );
static VOID Paint( );

LRESULT CALLBACK UI_WndProc( HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam );
VOID UI_Entry( );
BOOL UI_Create( );
VOID UI_Shutdown( );
VOID UI_QueuePaint( );

typedef struct {
	BYTE		pad0[ cacheline ];
	HFONT		hDefaultFont;
	List		GDIResources;		// GdiplusBase*; Pens, Brushes, Fonts, etc
	Size		defaultFontSize;
	Bitmap*		offscreen;			// not in the usual GDI resource list
	Graphics*	graphics;
	Size		windowSize;

	UIElement	uicomponent;		// dropdown for components
	UIElement	uiweight;			// the edit for the wt%
	UIElement	uiweightspin;		// updown arrows, for refinement of the wt%
	UIElement	uibalance;			// makes the selected component the balance
	UIElement	uicoi;				// makes the selected component the component of interest
	UIElement	uipressure;			// [gap] then pressure in kPa
	UIElement	uipressurespin;		// updown arrows
	UIElement	uiplates;			// extra plates
	UIElement	uiplatespin;		// updown arrows
	UIElement	uitoggleview;		// toggle between distillation simulation and VLE data

	UIElement	uihidecomponents;	// hide the list of modelled components
	UIElement	uihideunifac;		// show unifac model
	UIElement	uihideideal;		// show ideal solution model

	UIElement	uivlle;				// VLLE
	UIElement	uidryorganics;		// assume organic phase is free of water
	UIElement	uipurewater;		// assume water phase is free of organics. poor predictions with polar organics

	UIElement	uihideliquidpurities;	// residue and distillate purity
	UIElement	uihidevapourpurity;	// immediate vapour purity
	UIElement	uihiderecovery;		// total COI recovery

	UINT			numUIElements;
	BOOL			blockEditMessage;	// stop any edit callbacks
	BOOL			drawVLE;			// if false (default), draw distillation simulation
	INT				rawSelectedCOI;		// last selected COI. ReqCOI is the computed cached one.

	List			pathPointList;		// PointF; used when converting axis space to screen space
	List			pathRenderData;		// LineRenderData
	MissingInteraction missingInteractions[MAX_MISSING_INTERACTIONS];
	UINT			numMissingInteractions;

#define DefLGap (8)		// usually x values
#define DefSGap (2)		// usually y

	// dynamically allocated
	FontFamily* ff_segoe;
	Font* segoe_8;
	Font* segoe_8_bold;
	Font* segoe_dh;
	Font* segoe_dh_bold;

	// around the UI/legend
	Pen* pen_topWindowBar;
	Pen* pen_InfoIdealDash;
	Pen* pen_InfoUNIFACLine;
	SolidBrush* brush_UIText;
	SolidBrush* brush_componentText;
	SolidBrush* brush_COIIsMVCText;
	SolidBrush* brush_COIIsSelectedText;
	SolidBrush* brush_componentListBg;
	Pen* brush_componentListOutline;
	SolidBrush* brush_legendText;
	SolidBrush* brush_warningText;

	// axis and grid lines
	Pen* pen_axis;
	SolidBrush* brush_axisArrow;
	Pen* pen_denomLineBold;
	Pen* pen_denomLineNormal;
	Pen* pen_denomNotch;
	SolidBrush* brush_notchValue;

	// ideal solution
	Pen* pen_idealT;
	Pen* pen_idealxWt;
	Pen* pen_idealyWt;
	Pen* pen_idealRecovery;
	Pen* pen_idealDistillateWt;
	Pen* pen_idealVLEx;
	Pen* pen_idealVLEy;

	// UNIFAC
	Pen* pen_UNIFACT;
	Pen* pen_UNIFACxWt;
	Pen* pen_UNIFACyWt;
	Pen* pen_UNIFACRecovery;
	Pen* pen_UNIFACDistillateWt;
	Pen* pen_UNIFACVLEx;
	Pen* pen_UNIFACVLEy;

	// for both UNIFAC and ideal solution
	GraphicsPath* path_Lines;
	Pen* pen_lineLookup[LINE_COMPLEMENT];
} InsulatedUILocalData;

static InsulatedUILocalData vars;

RequestedComputation CalcNextReqCompute( ) {
	UINT req = COMPUTE_NONE;

	if( SendMessage( vars.uihideideal.hwnd, BM_GETCHECK, 0, 0 ) != BST_CHECKED )
		req |= vars.drawVLE ? COMPUTE_IDEAL_VLE : COMPUTE_IDEAL_SIMULATION;
	if( SendMessage( vars.uihideunifac.hwnd, BM_GETCHECK, 0, 0 ) != BST_CHECKED )
		req |= vars.drawVLE ? COMPUTE_UNIFAC_VLE : COMPUTE_UNIFAC_SIMULATION;

	return ( RequestedComputation ) req;
}

static BOOL CreateUIElement( UIElement* element, UIElementType type, INT x, INT y, INT w, INT h, LPCTCHAR optWindowText ) {
	
	element->message_id = 1000 + vars.numUIElements;
	element->x = x;		element->y = y;
	element->w = w;		element->h = h;
	element->custom_data = 0;

	DWORD exStyle, style;
	LPCTCHAR className;

	switch( type ) {
	case UI_DROPDOWN:
		exStyle = WS_EX_CLIENTEDGE;
		style	= WS_VSCROLL | CBS_DROPDOWNLIST;
		className = TEXT( "COMBOBOX" );
		break;

	case UI_EDIT:
		exStyle = WS_EX_CLIENTEDGE;
		style	= ES_NUMBER | ES_AUTOHSCROLL;
		className = TEXT( "EDIT" );
		break;

	case UI_SPIN_ARROWS:
		exStyle = WS_EX_CLIENTEDGE;
		style	= UDS_SETBUDDYINT | UDS_ALIGNRIGHT | UDS_WRAP | UDS_ARROWKEYS | UDS_NOTHOUSANDS;
		className = UPDOWN_CLASS;
		break;

	case UI_CHECKBOX:
		exStyle   = 0;
		style     = BS_AUTOCHECKBOX;
		className = TEXT( "BUTTON" );
		break;
		
	case UI_BUTTON:
		exStyle   = WS_EX_CLIENTEDGE;
		style     = BS_PUSHBUTTON;
		className = TEXT("BUTTON");
		break;

	default:
		return FALSE;
	};

	element->hwnd = CreateWindowEx( exStyle, className, NULL, WS_CHILD | WS_VISIBLE | style, 
		x, y, w, h, gMain.hParentWnd, (HMENU) element->message_id, gMain.hInstanceApp, NULL );
	
	++vars.numUIElements;

	if( element->hwnd != NULL ) {
		SendMessage( element->hwnd, WM_SETFONT, ( WPARAM ) vars.hDefaultFont, TRUE );

		if( optWindowText )
			SendMessage( element->hwnd, WM_SETTEXT, 0, ( LPARAM ) optWindowText );

		return TRUE;
	}

	return FALSE;
}

static VOID SaltGraphBounds( GraphAxis* axis, FLOAT denoms ) {
	
	if( axis->rawMin == axis->cacheRawMin && axis->rawMax == axis->cacheRawMax )
		return;

	FLOAT rawMin, rawMax, rawRange, rawRangeMagnitude, smin;

	rawMin = axis->rawMin;
	rawMax = axis->rawMax;
	rawRange = rawMax - rawMin;
	if( rawRange <= FLT_EPSILON )
		rawRange = 1.f;

	rawRangeMagnitude = powf( 10.f, floorf( log10f( rawRange ) ) );

	CONST FLOAT multiples[ ] = { 0.5f, 1.f, 2.f, 4.f, 5.f };
	UINT outer;

	FLOAT bestMin = rawMin;
	FLOAT bestStep = rawRange / denoms;
	FLOAT bestError = FLT_MAX;

	smin = rawMin;

	// outer loop truncates min down to the nearest multiple of the above
	// 
	for( outer=0; outer<ARRAYSIZE( multiples ); ++outer ) {

		// go to multiple
		if( fabsf( rawMin ) > FLT_EPSILON ) {
			smin = ( multiples[ outer ] * rawRangeMagnitude ) * floorf( rawMin / ( multiples[ outer ] * rawRangeMagnitude ) );
		}

		FLOAT range, roughStep, magnitude;

		range	  = rawMax - smin;
		roughStep = range / denoms;
		magnitude = powf( 10.f, floorf( log10f( roughStep ) ) );

		CONST FLOAT steps[ ] = { 1.f, 1.5f, 2.f, 3.f, 4.f, 5.f, 6.f, 10.f };
		CONST FLOAT epsilon  = -0.01f * magnitude;		// allow us to undershoot by 1%, so we can get better coverage

		UINT i;
		for( i=0; i<ARRAYSIZE( steps ); ++i ) {
			FLOAT trialstep = steps[ i ] * magnitude;

			FLOAT error = ( trialstep*denoms ) - range;
			if( error <= epsilon )
				continue;

			// if this min + range is a better representation, use that
			if( bestError > error ) {
				bestError	= error;
				bestMin		= smin;
				bestStep	= trialstep;
			}

			break;
		}

		// no need for extra iterations
		if( fabsf( rawMin ) <= FLT_EPSILON )
			break;
	}

	// write results
	axis->smin = bestMin;
	axis->step = bestStep;

	axis->cacheRawMin = rawMin;
	axis->cacheRawMax = rawMax;
}

static VOID InitGraphBounds( GraphAxis* axis, LPCWSTR label, FLOAT rawMin, FLOAT rawMax ) {
	axis->rawMin = rawMin;
	axis->rawMax = rawMax;

	axis->cacheRawMin = rawMin - 1.f;
	axis->cacheRawMax = rawMax + 1.f;
	axis->label = label;

	// smin, step will be computed during render
}

static VOID DrawAxisArrow( CONST Brush* brush, CONST PointF* point, FLOAT size, BOOL horizontal ) {
	PointF points[ 3 ];

	if( horizontal ) {
		// pointing right
		points[0] = PointF( point->X,        point->Y );				// tip
		points[1] = PointF( point->X - size, point->Y - size*0.5f );	// top left
		points[2] = PointF( point->X - size, point->Y + size*0.5f );	// bottom left
	}
	else {
		// pointing up
		points[0] = PointF( point->X,          point->Y );				// tip
		points[1] = PointF( point->X - size*0.5f, point->Y + size);		// bottom left
		points[2] = PointF( point->X + size*0.5f, point->Y + size);		// bottom right
	}

	SmoothingMode oldSmoothing = vars.graphics->GetSmoothingMode( );
	vars.graphics->SetSmoothingMode( SmoothingModeAntiAlias );
	vars.graphics->FillPolygon( brush, points, ARRAYSIZE( points ) );
	vars.graphics->SetSmoothingMode( oldSmoothing );
}

static VOID BuildGraphLines( GraphPaper* graph ) {

	ListClearMaintainAlloc( &vars.pathPointList, LIST_PRIORITY_BACK );
	ListClearMaintainAlloc( &vars.pathRenderData, LIST_PRIORITY_BACK );

	FLOAT fRawMin, fRawMax;
	fRawMin = FLT_MAX;
	fRawMax = -FLT_MAX;

	// better do this outside the lock, not sure of cost
	vars.uihideliquidpurities.custom_data = SendMessage( vars.uihideliquidpurities.hwnd, BM_GETCHECK, 0, 0 );
	vars.uihidevapourpurity.custom_data = SendMessage( vars.uihidevapourpurity.hwnd, BM_GETCHECK, 0, 0 );
	vars.uihiderecovery.custom_data = SendMessage( vars.uihiderecovery.hwnd, BM_GETCHECK, 0, 0 );
	vars.uihideideal.custom_data = SendMessage( vars.uihideideal.hwnd, BM_GETCHECK, 0, 0 );
	vars.uihideunifac.custom_data = SendMessage( vars.uihideunifac.hwnd, BM_GETCHECK, 0, 0 );

	// handle synced operations first (the lines)
	AcquireSRWLockShared( &graph->lock );
	{
		// (also, this is synced)
		vars.numMissingInteractions = graph->rnumMissing;

		if( vars.numMissingInteractions > 0 ) {
			UINT clampedMissing = vars.numMissingInteractions;
			if( clampedMissing > ARRAYSIZE( graph->rmissing ) )
				clampedMissing = ARRAYSIZE( graph->rmissing );

			memcpy_s( vars.missingInteractions, sizeof( vars.missingInteractions ), graph->rmissing, sizeof( MissingInteraction ) * clampedMissing );
		}

		UINT gl, glcount;
		List* lines, *points;
		GraphLine* line;

		lines = &graph->lines;
		glcount = ListSize( lines );

		ListReserve( &vars.pathRenderData, glcount, LIST_PRIORITY_BACK, FALSE );
		LineRenderData tmpRender;

		// for now, only do this on the y axis (Temperature)
		// maybe revisit if more functionality is added

		for( gl=0; gl<glcount; ++gl ) {
			line = *ListPtr( GraphLine*, lines, gl );
			if( !line )
				continue;
			Assert( line->renderSlot == gl );

			points = &line->points;

			UINT count;
			count = ListSize( points );
			if( !count )
				continue;

			BOOL shouldDraw = TRUE;
			BOOL setMinMax  = TRUE;
			LineID id = line->id;

			switch( id ) {
			case IDEAL_SIM_COI_XWT:		// liquid purities
			case IDEAL_SIM_COI_DSTLWT:
			case UNIFAC_SIM_COI_XWT:
			case UNIFAC_SIM_COI_DSTLWT:
				shouldDraw = vars.uihideliquidpurities.custom_data != BST_CHECKED;
				break;

			case IDEAL_SIM_COI_YWT:
			case UNIFAC_SIM_COI_YWT:
				shouldDraw = vars.uihidevapourpurity.custom_data != BST_CHECKED;
				break;

			case IDEAL_SIM_COI_RECOVERY:
			case UNIFAC_SIM_COI_RECOVERY:
				shouldDraw = vars.uihiderecovery.custom_data != BST_CHECKED;
				break;

			default:
				break;
			};

			if( shouldDraw ) {
				// second test
				if( id >= IDEAL_START && id <= IDEAL_END ) {
					shouldDraw = vars.uihideideal.custom_data != BST_CHECKED;
				}
				else if( id >= UNIFAC_START && id <= UNIFAC_END ) {
					shouldDraw = vars.uihideunifac.custom_data != BST_CHECKED;
				}
			}

			if( line->altYAxis )
				setMinMax = FALSE;

			// now do the work we have marked

			if( shouldDraw ) {
				// for this line, record the start and end position in the point list
				tmpRender.startIndex	= ListSize( &vars.pathPointList );
				tmpRender.count			= count;
				tmpRender.pen			= vars.pen_lineLookup[ id ];
				tmpRender.renderOnAltYAxis = line->altYAxis;

				// set aside needed space in point list
				ListReserve( &vars.pathPointList, vars.pathPointList.size + count, LIST_PRIORITY_BACK, FALSE );
				vars.pathPointList.size += count;

				// now copy it over
				// we do this so the simulation thread doesn't hang while waiting for us to draw lines - minimise time spent in this lock
				memcpy_s( ListPtr( PointF, &vars.pathPointList, tmpRender.startIndex ), count * sizeof( PointF ), 
					ListPtr( PointF, points, 0 ), count * sizeof( PointF ) );

				ListPushBack( &vars.pathRenderData, 4, LIST_PRIORITY_BACK, &tmpRender );
			}

			// even if we aren't drawing, compute min/max so the scales don't change

			if( setMinMax ) {
				fRawMin  = fminf( fRawMin, line->minYVal );
				fRawMax  = fmaxf( fRawMax, line->maxYVal );
			}
		}
	}
	ReleaseSRWLockShared( &graph->lock );

	// now set the axis
	if( fRawMin != FLT_MAX && fRawMax != -FLT_MAX ) {

		// for VLE, draw a zoomed in graph
		if( vars.drawVLE ) {
			fRawMin = fRawMin;
			fRawMax = fRawMax;
		}

		// for the distillation, try to start for 0 degrees
		else {
			if( fRawMin < 0.f )
				fRawMin = fRawMin - 10.f;

			else if( fRawMin >= 0.f && fRawMin < 100.f )
				fRawMin = 0.f;

			else fRawMin = fRawMin - 100.f;

			fRawMax = fRawMax + 10.f;
		}

		graph->y.rawMin = fRawMin;
		graph->y.rawMax = fRawMax;
	}
}

static VOID DrawGraphPaper( PointF* informationPoint ) {

	CONST FLOAT			arrowSize = 8.f;

	// four corners
	PointF topLeft		( vars.uicomponent.x + DefLGap*3.5f, vars.uipressure.y + vars.uipressure.h + DefLGap );
	PointF bottomRight	( vars.windowSize.Width - ( topLeft.X - arrowSize ), vars.windowSize.Height - topLeft.X );
	// new change: take off arrow size here, so there's not so much whitespace
	// new change: needed because the 'equal gap' is done based off the arrow tip, not the axis itself

	PointF bottomLeft	( topLeft.X, bottomRight.Y );
	PointF topRight		( bottomRight.X, topLeft.Y );

	// draw the primary x and y axis
	{
		vars.graphics->DrawLine( vars.pen_axis, bottomLeft, topLeft );
		vars.graphics->DrawLine( vars.pen_axis, bottomLeft, bottomRight );

		DrawAxisArrow( vars.brush_axisArrow, &topLeft, arrowSize, FALSE );
		DrawAxisArrow( vars.brush_axisArrow, &bottomRight, arrowSize, TRUE );
	}

	// set where the components list will draw
	informationPoint->X = topLeft.X + arrowSize;
	informationPoint->Y = topLeft.Y + arrowSize;

	// now trim the values in a bit so the maximum x/y values aren't on the arrow

	topLeft.Y += ( arrowSize + DefLGap );
	topRight.X -= ( arrowSize + DefLGap );
	bottomRight.X -= ( arrowSize + DefLGap );

	GraphPaper* graph = ( vars.drawVLE ) ? ( &gUI.VLE ) : ( &gUI.Distillation );
	BuildGraphLines( graph );

	// if wanted, draw the alternative y axis line
	// this is down here because it looks weird if it uses the untrimmed bottomRight/topRight
	CONST BOOL useAltYAxis = graph->altY.rawMin != graph->altY.rawMax;
	if( useAltYAxis ) {
		vars.graphics->DrawLine( vars.pen_axis, bottomRight, topRight );
		DrawAxisArrow( vars.brush_axisArrow, &topRight, arrowSize, FALSE );
	}
	CONST FLOAT altAxisShift = topRight.X - topLeft.X;

	CONST UINT xDenoms = 50;		// total number of denominations
	CONST UINT yDenoms = 50;
	CONST UINT xBold   = 5;			// every x denominations, draw the value and make the grid line bold
	CONST UINT yBold   = 5;

	SaltGraphBounds( &graph->x, xDenoms );
	SaltGraphBounds( &graph->y, yDenoms );

	if( useAltYAxis )
		SaltGraphBounds( &graph->altY, yDenoms );

	WCHAR buffer[ 16 ];

	PointF lineStart, lineEnd;
	PointF notchStart, notchEnd;
	PointF midPoint;

	// for measuring text
	CONST RectF layoutRect(0.f, 0.f, 0.f, 0.f);
	RectF boundingBox;

	for( UINT isProgressingVertically=0; isProgressingVertically<2; ++isProgressingVertically ) {
		FLOAT movingCoord, value;
		UINT denoms, bold;
		FLOAT bestMidPointDist = FLT_MAX;

		if( !isProgressingVertically ) {
			denoms = xDenoms;
			bold   = xBold;

			// x denoms draws vertical lines
			lineStart.Y = bottomLeft.Y;
			lineEnd.Y = topLeft.Y;
		}
		else {
			denoms = yDenoms;
			bold   = yBold;

			// y denoms draws horizontal lines (progressing vertically up the page)
			lineStart.X = bottomLeft.X;
			lineEnd.X = bottomRight.X;
		}

		for( UINT i=0; i<=denoms; ++i ) {
			if( !isProgressingVertically ) {
				movingCoord = FRemapExtrapolate( i, 0.f, denoms, bottomLeft.X, bottomRight.X );
				lineStart.X = lineEnd.X = movingCoord;
			}
			else {
				movingCoord = FRemapExtrapolate( i, 0.f, denoms, bottomLeft.Y, topLeft.Y );
				lineStart.Y = lineEnd.Y = movingCoord;
			}

			BOOL useBold = ( i%bold ) == 0;

			// i=0 and i=denoms are the axis lines
			// there are either two or three axis. don't draw over that...
			if( i>0 ) {
				if( i == denoms && useAltYAxis && !isProgressingVertically ) {
					// ... but only if we're actually using the alt y axis
					// when we're progressing horizontally, we're drawing vertical lines
				}
				else {
					vars.graphics->DrawLine( useBold ? ( vars.pen_denomLineBold ) : ( vars.pen_denomLineNormal ), lineStart, lineEnd );
				}
			}

			if( !useBold )
				continue;

			// draw the number this represents
			notchStart = notchEnd = lineStart;

			if( !isProgressingVertically ) {
				notchEnd.Y -= arrowSize*0.5f;
				notchStart.Y += arrowSize*0.5f;		// drawing vertical lines
			}
			else {
				notchStart.X -= arrowSize*0.5f;
				notchEnd.X += arrowSize*0.5f;		// drawing horizontal lines
			}

			vars.graphics->DrawLine( vars.pen_denomNotch, notchStart, notchEnd );

			// if we're drawing horizontal lines and using the alt axis, draw the notch
			if( useAltYAxis && isProgressingVertically ) {
				FLOAT oldSX, oldEX;
				oldSX = notchStart.X;
				oldEX = notchEnd.X;

				notchStart.X += altAxisShift;		// shift to y axis on the right side of the page
				notchEnd.X += altAxisShift;

				vars.graphics->DrawLine( vars.pen_denomNotch, notchStart, notchEnd );

				notchStart.X = oldSX;				// restore back to the left side
				notchEnd.X = oldEX;
			}

			// we want to draw the axis title next to a notch value
			// save the nearest one to the middle
			FLOAT midDist = fabsf( i / ( FLOAT ) denoms - 0.5f );
			if( bestMidPointDist >= midDist ) {
				bestMidPointDist = midDist;

				if( isProgressingVertically )
					midPoint.Y = notchStart.Y;
				else midPoint.X = notchStart.X;
			}

			if( !isProgressingVertically ) 
				value = graph->x.smin + i * graph->x.step;
			else value = graph->y.smin + i * graph->y.step;

			swprintf_s( buffer, ARRAYSIZE( buffer ), L"%g", value );

			INT len = wcslen( buffer );
			vars.graphics->MeasureString( buffer, len, vars.segoe_dh, layoutRect, &boundingBox );

			if( !isProgressingVertically ) {
				notchStart.X -= boundingBox.Width*0.5f;
			}
			else {
				notchStart.Y -= boundingBox.Height*0.5f;
				notchStart.X -= boundingBox.Width;
			}

			vars.graphics->DrawString( buffer, len, vars.segoe_dh, notchStart, vars.brush_notchValue );

			// finally, do the value for the alt y axis
			// don't draw the minimum (i=0) since it will overlap with the axis arrow (bottom right)
			if( useAltYAxis && isProgressingVertically && ( i>0 ) ) {
				notchEnd.X = lineEnd.X + arrowSize*0.5f;
				notchEnd.Y = notchStart.Y;		// already alligned

				value = graph->altY.smin + i * graph->altY.step;
				swprintf_s( buffer, ARRAYSIZE( buffer ), L"%g", value );

				vars.graphics->DrawString( buffer, -1, vars.segoe_dh, notchEnd, vars.brush_notchValue );
			}
		}
	}

	// finally, draw the axis labels
	if( graph->x.label ) {
		PointF labelPoint( midPoint.X, vars.windowSize.Height - ( DefSGap + vars.segoe_dh_bold->GetHeight( vars.graphics ) ) );

		INT len = wcslen( graph->x.label );
		vars.graphics->MeasureString( graph->x.label, len, vars.segoe_dh_bold, layoutRect, &boundingBox );

		// center about mid point
		labelPoint.X -= boundingBox.Width*0.5f;
		vars.graphics->DrawString( graph->x.label, len, vars.segoe_dh_bold, labelPoint, vars.brush_notchValue );
	}

	if( graph->y.label ) {
		GraphicsState state = vars.graphics->Save( );
		PointF labelPoint( 0.f, midPoint.Y );

		vars.graphics->TranslateTransform( labelPoint.X, labelPoint.Y );
		vars.graphics->RotateTransform( -90.f );

		INT len = wcslen( graph->y.label );
		vars.graphics->MeasureString( graph->y.label, len, vars.segoe_dh_bold, layoutRect, &boundingBox );

		// the negative doesn't make sense to me here since 0 should give no clearance with the window border
		vars.graphics->DrawString( graph->y.label, len, vars.segoe_dh_bold, PointF( -boundingBox.Width*0.5f, -DefSGap ), vars.brush_notchValue );
		vars.graphics->Restore( state );
	}

	if( graph->altY.label ) {
		GraphicsState state = vars.graphics->Save( );
		PointF labelPoint( vars.windowSize.Width, midPoint.Y );

		vars.graphics->TranslateTransform( labelPoint.X, labelPoint.Y );
		vars.graphics->RotateTransform( 90.f );

		INT len = wcslen( graph->altY.label );
		vars.graphics->MeasureString( graph->altY.label, len, vars.segoe_dh_bold, layoutRect, &boundingBox );

		vars.graphics->DrawString( graph->altY.label, len, vars.segoe_dh_bold, PointF( -boundingBox.Width*0.5f, 0.f ), vars.brush_notchValue );
		vars.graphics->Restore( state );
	}

	// now we can finally draw the lines that we built earlier
	SmoothingMode prevSmoothing = vars.graphics->GetSmoothingMode( );
	vars.graphics->SetSmoothingMode( SmoothingModeAntiAlias );

	UINT rl, rlcount;
	LineRenderData* data;

	rlcount = ListSize( &vars.pathRenderData );

	for( rl=0; rl<rlcount; ++rl ) {

		data = ListPtr( LineRenderData, &vars.pathRenderData, rl );
		
		FLOAT minX, minY, maxX, maxY;

		minX = graph->x.smin;
		maxX = minX + xDenoms * graph->x.step;

		Assert( !data->renderOnAltYAxis || useAltYAxis );		// can't axis for alt y axis when it doesn't exist
		if( data->renderOnAltYAxis && useAltYAxis ) {
			minY = graph->altY.smin;
			maxY = minY + yDenoms * graph->altY.step;
		}
		else {
			minY = graph->y.smin;
			maxY = minY + yDenoms * graph->y.step;
		}

		UINT start, count, i;
		PointF *writePoint, tmpPoint;

		start = data->startIndex;
		count = data->count;

		for( i=0; i<count; ++i ) {
			writePoint	= ListPtr( PointF, &vars.pathPointList, start + i );
			tmpPoint	= *writePoint;
			tmpPoint.X	= FRemapExtrapolate( tmpPoint.X, minX, maxX, bottomLeft.X, bottomRight.X );
			tmpPoint.Y	= FRemapExtrapolate( tmpPoint.Y, minY, maxY, bottomLeft.Y, topLeft.Y );

			*writePoint = tmpPoint;
		}

		vars.path_Lines->Reset( );
		vars.path_Lines->AddLines( ListPtr( PointF, &vars.pathPointList, start ), count );
		vars.graphics->DrawPath( data->pen, vars.path_Lines );
	}

	vars.graphics->SetSmoothingMode( prevSmoothing );
}

static VOID DrawLegendItem( LPCWSTR text, UIElement* uibase, CONST Pen* linePen, PointF* colorPosL, PointF* colorPosR, PointF* textPos ) {
	
	colorPosL->Y = colorPosR->Y = uibase->y + uibase->h * 0.5f;
	textPos->Y	 = colorPosR->Y - vars.segoe_dh_bold->GetHeight( vars.graphics )*0.5f;

	vars.graphics->DrawLine( linePen, *colorPosL, *colorPosR );
	vars.graphics->DrawString( text, -1, vars.segoe_dh_bold, *textPos, vars.brush_legendText );
}

static VOID Paint( ) {
	vars.graphics->Clear( Color( 255, 255, 255, 255 ) );
	vars.graphics->SetTextRenderingHint( TextRenderingHintClearTypeGridFit );

	UINT i, count;
	PointF informationPoint;
	WCHAR buffer[ 64 ];

	/*
		Draw the graph
	*/
	DrawGraphPaper( &informationPoint );

	/*
		UI components
	*/
	{
		// top line of the window (not the graph)
		vars.graphics->DrawLine( vars.pen_topWindowBar, 0, 0, vars.windowSize.Width, 0 );

		PointF      headerPoint( vars.uicomponent.x, vars.uicomponent.y - DefSGap - vars.segoe_dh->GetHeight( vars.graphics ) );
		LPCWSTR		string;
		INT stringLen;

		// above the component dropdown
		string = L"Component";		stringLen = wcslen( string );
		vars.graphics->DrawString( string, stringLen, vars.segoe_dh_bold, headerPoint, vars.brush_UIText );

		// above the text input
		headerPoint.X = vars.uiweight.x;
		string = L"Weight%";		stringLen = wcslen( string );
		vars.graphics->DrawString( string, stringLen, vars.segoe_dh_bold, headerPoint, vars.brush_UIText );

		// pressure
		headerPoint.X = vars.uipressure.x;
		string = L"P (kPa)";		stringLen = wcslen( string );
		vars.graphics->DrawString( string, stringLen, vars.segoe_dh_bold, headerPoint, vars.brush_UIText );

		headerPoint.X = vars.uiplates.x;
		string = L"Plates";		stringLen = wcslen( string );
		vars.graphics->DrawString( string, stringLen, vars.segoe_dh_bold, headerPoint, vars.brush_UIText );

		// the little lines beside the checkboxes
		PointF lineStart, lineEnd;
		lineStart.X = vars.uihideunifac.x - DefLGap * 3.f;
		lineEnd.X	= vars.uihideunifac.x - DefLGap;

		lineStart.Y = lineEnd.Y = vars.uihideunifac.y + ( vars.uihideunifac.h - vars.pen_InfoUNIFACLine->GetWidth( ) )*0.5f;
		vars.graphics->DrawLine( vars.pen_InfoUNIFACLine, lineStart, lineEnd );

		lineStart.Y = lineEnd.Y = vars.uihideideal.y + ( vars.uihideideal.h - vars.pen_InfoIdealDash->GetWidth( ) )*0.5f;
		vars.graphics->DrawLine( vars.pen_InfoIdealDash, lineStart, lineEnd );

		PointF colorPosL, colorPosR, textPos;

		colorPosL.X = vars.uihideliquidpurities.x + vars.uihideliquidpurities.w + DefLGap * 4;
		colorPosR.X = colorPosL.X + DefLGap * 1.5f;
		textPos.X	= colorPosR.X + DefSGap;

		// draw the legend
		if( vars.drawVLE ) {

			// liquid 
			// vapour

			DrawLegendItem( L"Liquid mol%", &vars.uihideliquidpurities, vars.pen_UNIFACVLEx, &colorPosL, &colorPosR, &textPos );
			DrawLegendItem( L"Vapour mol%", &vars.uihidevapourpurity, vars.pen_UNIFACVLEy, &colorPosL, &colorPosR, &textPos );
		}
		else {

			// reboiler		distillate
			// vapour		temperature
			// recovery

			DrawLegendItem( L"Residue purity", &vars.uihideliquidpurities, vars.pen_UNIFACxWt, &colorPosL, &colorPosR, &textPos );
			DrawLegendItem( L"Vapour purity", &vars.uihidevapourpurity, vars.pen_UNIFACyWt, &colorPosL, &colorPosR, &textPos );
			DrawLegendItem( L"Recovery", &vars.uihiderecovery, vars.pen_UNIFACRecovery, &colorPosL, &colorPosR, &textPos );

			FLOAT advance = 110.f + DefLGap;

			// next column
			colorPosL.X += advance;
			colorPosR.X += advance;
			textPos.X += advance;

			DrawLegendItem( L"Distillate purity", &vars.uihideliquidpurities, vars.pen_UNIFACDistillateWt, &colorPosL, &colorPosR, &textPos );
			DrawLegendItem( L"Head temperature", &vars.uihidevapourpurity, vars.pen_UNIFACT, &colorPosL, &colorPosR, &textPos );
		}
	}

	/*
		List all components
	*/
	if( SendMessage( vars.uihidecomponents.hwnd, BM_GETCHECK, 0, 0 ) != BST_CHECKED )
	{
		PointF		namePoint( informationPoint.X, informationPoint.Y );
		PointF		weightPoint( vars.uiweight.x, namePoint.Y );
		PointF		bpPoint( weightPoint.X - DefLGap, weightPoint.Y );		// (right alligned)
		PointF		missingInteractionPoint( vars.uibalance.x, bpPoint.Y );

		IndexedComponent* indexed;
		INT weightSum, numDraw;

		count = ListSize( &gSim.Indexed );
		weightSum = 0;
		numDraw = 0;

		// for computing b.p.
		FLOAT P, lnP;
		P	= gSim.ReqSimP;
		lnP = LnPNotComputed;

		// for calculating balance value
		for( i=0; i<count; ++i ) {
			indexed = ListPtr( IndexedComponent, &gSim.Indexed,i );
			if( i==gSim.ReqBalanceComponent ) {
				UNIFAC_CacheComponentBP( indexed, indexed->uit_bp, P, &lnP, InDegC );
				++numDraw;		// even at 0%, we draw the balance
				continue;
			}

			// again, the COI is always drawn, even at 0%
			if( indexed->input_weight > 0 || i==gSim.ReqCOI ) {
				UNIFAC_CacheComponentBP( indexed, indexed->uit_bp, P, &lnP, InDegC );
				weightSum = weightSum + indexed->input_weight;
				++numDraw;
			}
		}

		if( numDraw > 0 ) {
			SolidBrush* pbrush;
			Font* pfont;
			FLOAT componentHeight, balanceHeight, addHeight;
			INT curweight;
			RectF boundingBox;
			CONST RectF layoutRect(0.f, 0.f, 0.f, 0.f);

			componentHeight = vars.segoe_8->GetHeight( vars.graphics );
			balanceHeight	= vars.segoe_8_bold->GetHeight( vars.graphics );

			// draw the background
			{
				INT numBalance		= ( gSim.ReqBalanceComponent >= 0 && gSim.ReqBalanceComponent < count ) ? 1 : 0;
				INT numComponent	= numDraw - numBalance;

				RectF bgRect( namePoint.X, namePoint.Y, vars.uiweight.x + vars.uiweight.w - namePoint.X, 
					componentHeight * numComponent + balanceHeight * numBalance + DefSGap * ( numDraw - 1 ) );

				vars.graphics->FillRectangle( vars.brush_componentListBg, bgRect );
				vars.graphics->DrawRectangle( vars.pen_denomLineBold, bgRect );
			}

			for( i=0; i<count; ++i ) {
				indexed = ListPtr( IndexedComponent, &gSim.Indexed,i );

				// balance and COI always draw
				if( i==gSim.ReqBalanceComponent ) {
					curweight = ( weightSum < 100 ) ? ( 100 - weightSum ) : 0;
				}
				else {
					curweight = indexed->input_weight;

					if( (curweight <= 0) && (i != gSim.ReqCOI) ) 
						continue;
				}

				// COI is blue
				if( i==gSim.ReqCOI ) {
					pbrush = ( i==vars.rawSelectedCOI ) ? vars.brush_COIIsSelectedText : vars.brush_COIIsMVCText;
					pfont  = vars.segoe_8_bold;
					addHeight = DefSGap + balanceHeight;
				}
				else {
					pbrush = vars.brush_componentText;
					pfont  = vars.segoe_8;
					addHeight = DefSGap + componentHeight;
				}

				// draw column of names, pure boiling points, and weights
				vars.graphics->DrawString( indexed->name.str, (indexed->name.allocSize-1) / sizeof( WCHAR ), pfont, namePoint, pbrush );

				swprintf_s( buffer, ARRAYSIZE( buffer ), L"%d °C", ( ( INT ) roundf( indexed->uit_bp->bpDegC_Or_K ) ) );

				INT len = wcslen( buffer );
				vars.graphics->MeasureString( buffer, len, pfont, layoutRect, &boundingBox );

				PointF tmpBpPoint = bpPoint;
				tmpBpPoint.X -= boundingBox.Width;

				vars.graphics->DrawString( buffer, -1, pfont, tmpBpPoint, pbrush );

				swprintf_s( buffer, ARRAYSIZE( buffer ), L"%d%%", curweight );
				vars.graphics->DrawString( buffer, -1, pfont, weightPoint, pbrush );

				if( i==gSim.ReqBalanceComponent ) {
					LPCWSTR BAL = L"BAL";
					len = wcslen( BAL );

					vars.graphics->MeasureString( BAL, len, vars.segoe_8_bold, layoutRect, &boundingBox );

					PointF tmpCOIPoint( vars.uiweight.x + vars.uiweight.w, weightPoint.Y );
					tmpCOIPoint.X -= boundingBox.Width;

					vars.graphics->DrawString( BAL, len, vars.segoe_8_bold, tmpCOIPoint, pbrush );
				}

				// leave seperate for now
				namePoint.Y += addHeight;
				bpPoint.Y += addHeight;
				weightPoint.Y += addHeight;
			}

			if( vars.numMissingInteractions > 0 ) {
				LPCWSTR warning = L"WARNING: missing main group interactions";
				INT len = wcslen( warning );

				vars.graphics->DrawString( warning, len, vars.segoe_8_bold, missingInteractionPoint, vars.brush_warningText );
				missingInteractionPoint.Y += DefSGap + balanceHeight;

				for( i=0; i<vars.numMissingInteractions; ++i ) {
					MissingInteraction* mi = vars.missingInteractions + i;
					
					swprintf_s( buffer, ARRAYSIZE( buffer ), L"[%s %d with %s %d]", mi->sg1->str, mi->mg1, mi->sg2->str, mi->mg2 );
					vars.graphics->DrawString( buffer, -1, vars.segoe_8, missingInteractionPoint, vars.brush_warningText );
					missingInteractionPoint.Y += DefSGap + componentHeight;
				}

				// indicate if we ran out of interactions to show
				if( vars.numMissingInteractions > MAX_MISSING_INTERACTIONS ) {
					swprintf_s( buffer, ARRAYSIZE( buffer ), L"... %d omitted", vars.numMissingInteractions - MAX_MISSING_INTERACTIONS );
					vars.graphics->DrawString( buffer, -1, vars.segoe_8_bold, missingInteractionPoint, vars.brush_warningText );
				}
			}
		}
	}
}

UINT GraphIDToRenderSlot( LineID id ) {

	// may seem dumb to spell this out but this defines the render order and it needs to be intuitive to use
	switch( id ) {
	case IDEAL_SIM_T:			return 0;
	case UNIFAC_SIM_T:			return 1;

	case IDEAL_SIM_COI_XWT:		return 2;
	case UNIFAC_SIM_COI_XWT:	return 3;

	case IDEAL_SIM_COI_YWT:		return 4;
	case UNIFAC_SIM_COI_YWT:	return 5;

	case IDEAL_SIM_COI_RECOVERY:	return 6;
	case UNIFAC_SIM_COI_RECOVERY:	return 7;

	case IDEAL_SIM_COI_DSTLWT:	return 8;
	case UNIFAC_SIM_COI_DSTLWT:	return 9;

	case IDEAL_VLE_T_Xa:		return 0;
	case IDEAL_VLE_T_Xb:		return 1;
	case UNIFAC_VLE_T_Xa:		return 2;
	case UNIFAC_VLE_T_Xb:		return 3;

	case IDEAL_VLE_T_Ya:		return 4;
	case IDEAL_VLE_T_Yb:		return 5;
	case UNIFAC_VLE_T_Ya:		return 6;
	case UNIFAC_VLE_T_Yb:		return 7;

	default:
		break;
	};

	Assert( FALSE );
	return 0;
}

LRESULT CALLBACK UI_WndProc( HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam ) {

	switch(message)
	{
	case WM_ERASEBKGND:
		return 1;

	case WM_CTLCOLORSTATIC:
	{
		HWND control = (HWND)lParam;

		// this gets rid of the grey background
		// surely must be a better solution?
		if( control == vars.uihidecomponents.hwnd		|| control == vars.uihideunifac.hwnd		|| control == vars.uihideideal.hwnd ||
			control == vars.uihideliquidpurities.hwnd	|| control == vars.uihidevapourpurity.hwnd	|| control == vars.uihiderecovery.hwnd ||
			control == vars.uivlle.hwnd					|| control == vars.uidryorganics.hwnd		|| control == vars.uipurewater.hwnd ) 
		{
			HDC hdcStatic = (HDC)wParam;
			SetBkMode( hdcStatic, TRANSPARENT );	// ??
			return (LRESULT)GetStockObject( WHITE_BRUSH );
		}
	}
	break;

	case WM_PAINT:
	{
		HDC          hdc;
		PAINTSTRUCT  ps;

		hdc = BeginPaint(hWnd, &ps);

		if( vars.offscreen ) {
			Graphics _graphics( vars.offscreen );
			vars.graphics = &_graphics;

			Paint( );

			Graphics _flush( hdc );
			_flush.DrawImage( vars.offscreen, 0, 0 );
		}

		EndPaint(hWnd, &ps);
	}	return 0;

	case WM_DESTROY:
		if( gSim.hSimulationThread != NULL ) {
			AcquireSRWLockExclusive( &gSim.ReqSimulationLock );
			{
				gSim.ReqSimulation = SIMULATION_PENDING_SHUTDOWN;
			}
			ReleaseSRWLockExclusive( &gSim.ReqSimulationLock );
			
			// 
			SetEvent( gSim.hSimulationEvent );
			WaitForSingleObject( gSim.hSimulationThread, INFINITE );
			CloseHandle( gSim.hSimulationThread );
			CloseHandle( gSim.hSimulationEvent );
			gSim.hSimulationEvent  = NULL;
			gSim.hSimulationThread = NULL;
		}

		PostQuitMessage(0);
		return 0;

	case WM_GETMINMAXINFO:
	{
		MINMAXINFO* mmi = (MINMAXINFO*)lParam;

		mmi->ptMinTrackSize.x = 1430;
		mmi->ptMinTrackSize.y = 580;
	}	return 0;

	case WM_SIZE:
		vars.windowSize.Width	= LOWORD(lParam);
		vars.windowSize.Height	= HIWORD(lParam);

		delete vars.offscreen;
		vars.offscreen = new Bitmap( vars.windowSize.Width, vars.windowSize.Height );
		break;

	case WM_COMMAND:
	{
		if( vars.blockEditMessage )
			break;

		if( LOWORD( wParam ) == vars.uiweight.message_id ) {
			if( HIWORD( wParam ) == EN_CHANGE ) {
				UI_QueuePaint( );

				TCHAR buffer[ 16 ];
				GetWindowText( vars.uiweight.hwnd, buffer, 16 );

				if( buffer[ 0 ] == '\0' )
					break;

				BOOL translated;
				INT value = ( INT ) GetDlgItemInt( hWnd, vars.uiweight.message_id, &translated, FALSE );

				if( translated ) {
					if( value < 0 || value > 100 ) {
						value = vars.uiweight.custom_data;
						_stprintf_s( buffer, TEXT( "%d" ), value );

						// this doesn't get added to the message queue
						vars.blockEditMessage = TRUE;
						SetWindowText( vars.uiweight.hwnd, buffer );

						// move pointer to end so it doesn't jump around
						UINT len = _tcslen( buffer );
						SendMessage( vars.uiweight.hwnd, EM_SETSEL, ( WPARAM )len, ( LPARAM )len );
						vars.blockEditMessage = FALSE;
					}

					INT i = ( INT ) SendMessage( vars.uicomponent.hwnd, CB_GETCURSEL, 0, 0 );
					if( i >= 0 && ((UINT)i) < ListSize( &gSim.Indexed ) ) {
						IndexedComponent* indexed	= ListPtr( IndexedComponent, &gSim.Indexed, i );
						BOOL changed = indexed->input_weight != value;

						if( changed ) {
							RequestedComputation reqcompute = CalcNextReqCompute( );
							AcquireSRWLockExclusive( &gSim.ReqSimulationLock );

							indexed->input_weight  = value;
							UNIFAC_UpdateReqCOILocked( vars.rawSelectedCOI );
							gSim.ReqCompute = reqcompute;		// flush

							// request re-computation
							++gSim.ReqSimulation;
							ReleaseSRWLockExclusive( &gSim.ReqSimulationLock );
						
							if( gSim.hSimulationEvent )
								SetEvent( gSim.hSimulationEvent );

							BOOL hasOrganics, hasWater;
							UNIFAC_CanUseVLLEOptions( &hasOrganics, &hasWater );

							EnableWindow( vars.uidryorganics.hwnd, hasOrganics && hasWater );
							EnableWindow( vars.uipurewater.hwnd, hasOrganics && hasWater );
						}
					}

					vars.uiweight.custom_data = value;
				}
			}
		}
		else if( LOWORD( wParam ) == vars.uicomponent.message_id ) {
			if ( HIWORD(wParam) == CBN_SELCHANGE ) {

				INT i = ( INT ) SendMessage( vars.uicomponent.hwnd, CB_GETCURSEL, 0, 0 );
				if( i >= 0 && i < ListSize( &gSim.Indexed ) ) {
					IndexedComponent* indexed	= ListPtr( IndexedComponent, &gSim.Indexed, i );
					vars.blockEditMessage = TRUE;

					TCHAR buffer[ 16 ];
					_stprintf_s( buffer, TEXT( "%d" ), indexed->input_weight );
					SetWindowText( vars.uiweight.hwnd, buffer );

					// also set this, since we aren't calling the message
					vars.uiweight.custom_data = indexed->input_weight;
					EnableWindow( vars.uiweight.hwnd, ( i != gSim.ReqBalanceComponent ) );
					EnableWindow( vars.uiweightspin.hwnd, ( i != gSim.ReqBalanceComponent )  );
					vars.blockEditMessage = FALSE;
				}
			}
		}
		else if( LOWORD( wParam ) == vars.uiweightspin.message_id ) {
			
		}
		else if( LOWORD( wParam ) == vars.uibalance.message_id ) {
			if( HIWORD( wParam ) == BN_CLICKED ) {

				// mark the component as the balance one
				INT i = ( INT ) SendMessage( vars.uicomponent.hwnd, CB_GETCURSEL, 0, 0 );
				if( i >= 0 && i < ListSize( &gSim.Indexed ) ) {
					RequestedComputation reqcompute = CalcNextReqCompute( );
					AcquireSRWLockExclusive( &gSim.ReqSimulationLock );
					if(  gSim.ReqBalanceComponent != i ) 
						 gSim.ReqBalanceComponent = i;
					else gSim.ReqBalanceComponent = -1;		// toggle off

					UNIFAC_UpdateReqCOILocked( vars.rawSelectedCOI );
					gSim.ReqCompute = reqcompute;			// flush

					++gSim.ReqSimulation;
					ReleaseSRWLockExclusive( &gSim.ReqSimulationLock );

					if( gSim.hSimulationEvent )
						SetEvent( gSim.hSimulationEvent );

					// mark this not relevant
					EnableWindow( vars.uiweight.hwnd, !( gSim.ReqBalanceComponent == i ) );
					EnableWindow( vars.uiweightspin.hwnd, !( gSim.ReqBalanceComponent == i ) );

				#if REDUNDANT_PRINTS
					UI_QueuePaint( );
				#endif
				}
			}
		}
		else if( LOWORD( wParam ) == vars.uicoi.message_id ) {
			if( HIWORD( wParam ) == BN_CLICKED ) {

				// mark the component as the COI
				INT i = ( INT ) SendMessage( vars.uicomponent.hwnd, CB_GETCURSEL, 0, 0 );
				if( i >= 0 && i < ListSize( &gSim.Indexed ) ) {
					RequestedComputation reqcompute = CalcNextReqCompute( );
					AcquireSRWLockExclusive( &gSim.ReqSimulationLock );
					if( vars.rawSelectedCOI != i ) 
						vars.rawSelectedCOI = i;
					else vars.rawSelectedCOI = -1;		// toggle off (default to MVC)

					UNIFAC_UpdateReqCOILocked( vars.rawSelectedCOI );
					gSim.ReqCompute = reqcompute;		// flush

					++gSim.ReqSimulation;				// even though simulation didn't change, have to recompute everything
					ReleaseSRWLockExclusive( &gSim.ReqSimulationLock );

					if( gSim.hSimulationEvent )
						SetEvent( gSim.hSimulationEvent );

				#if REDUNDANT_PRINTS
					UI_QueuePaint( );
				#endif
				}
			}
		}
		else if( LOWORD( wParam ) == vars.uipressure.message_id ) {
			if( HIWORD( wParam ) == EN_CHANGE ) {
				TCHAR buffer[ 16 ];
				GetWindowText( vars.uipressure.hwnd, buffer, 16 );

				if( buffer[ 0 ] == '\0' )
					break;

				BOOL translated;
				INT value = GetDlgItemInt( hWnd, vars.uipressure.message_id, &translated, FALSE );

				if( translated ) {
					if( value < 1 || value > 300 ) {
						value = vars.uipressure.custom_data;
						_stprintf_s( buffer, TEXT( "%d" ), value );

						// this doesn't get added to the message queue
						vars.blockEditMessage = TRUE;
						SetWindowText( vars.uipressure.hwnd, buffer );

						// move pointer to end so it doesn't jump around
						UINT len = _tcslen( buffer );
						SendMessage( vars.uipressure.hwnd, EM_SETSEL, ( WPARAM )len, ( LPARAM )len );
						vars.blockEditMessage = FALSE;
					}

					if( value != vars.uipressure.custom_data ) {
						RequestedComputation reqcompute = CalcNextReqCompute( );
						AcquireSRWLockExclusive( &gSim.ReqSimulationLock );
						{
							UNIFAC_UpdateReqCOILocked( vars.rawSelectedCOI );		// pretty unlikely, but volatility can flip so better re-check
							gSim.ReqCompute = reqcompute;					// flush
							gSim.ReqSimP = value;

							// request re-computation
							++gSim.ReqSimulation;
						}
						ReleaseSRWLockExclusive( &gSim.ReqSimulationLock );

						if( gSim.hSimulationEvent )
							SetEvent( gSim.hSimulationEvent );
					}

					vars.uipressure.custom_data = value;
				}

				UI_QueuePaint( );
			}
		}
		else if( LOWORD( wParam ) == vars.uiplates.message_id ) {
			if( HIWORD( wParam ) == EN_CHANGE ) {
				TCHAR buffer[ 16 ];
				GetWindowText( vars.uiplates.hwnd, buffer, 16 );

				if( buffer[ 0 ] == '\0' )
					break;

				BOOL translated;
				INT value = GetDlgItemInt( hWnd, vars.uiplates.message_id, &translated, FALSE );

				if( translated ) {
					if( value < 0 || value > 10 ) {
						value = vars.uiplates.custom_data;
						_stprintf_s( buffer, TEXT( "%d" ), value );

						// this doesn't get added to the message queue
						vars.blockEditMessage = TRUE;
						SetWindowText( vars.uiplates.hwnd, buffer );

						// move pointer to end so it doesn't jump around
						UINT len = _tcslen( buffer );
						SendMessage( vars.uiplates.hwnd, EM_SETSEL, ( WPARAM )len, ( LPARAM )len );
						vars.blockEditMessage = FALSE;
					}

					if( value != vars.uiplates.custom_data ) {
						RequestedComputation reqcompute = CalcNextReqCompute( );
						AcquireSRWLockExclusive( &gSim.ReqSimulationLock );
						{
							gSim.ReqCompute = reqcompute;				// flush
							gSim.ReqPlates = 1 + value;					// the UI element is extra plates, so it starts at zero

							// request re-computation
							++gSim.ReqSimulation;
						}
						ReleaseSRWLockExclusive( &gSim.ReqSimulationLock );

						if( gSim.hSimulationEvent )
							SetEvent( gSim.hSimulationEvent );
					}

					vars.uiplates.custom_data = value;
				}

				UI_QueuePaint( );
			}
		}
		else if( LOWORD( wParam ) == vars.uipressurespin.message_id ) {
		}
		else if( LOWORD( wParam ) == vars.uitoggleview.message_id || LOWORD( wParam ) == vars.uihideunifac.message_id || LOWORD( wParam ) == vars.uihideideal.message_id ) {
			if( HIWORD( wParam ) == BN_CLICKED ) {

				if( LOWORD( wParam ) == vars.uitoggleview.message_id ) {
					vars.drawVLE = !vars.drawVLE;

					EnableWindow( vars.uihideliquidpurities.hwnd, !vars.drawVLE );
					EnableWindow( vars.uihidevapourpurity.hwnd, !vars.drawVLE );
					EnableWindow( vars.uihiderecovery.hwnd, !vars.drawVLE );
				}

				RequestedComputation nextReq = CalcNextReqCompute( );
				if( ( nextReq & gSim.ReqCompute ) != nextReq ) {
					
					// if we didn't already ask for this, wake the thread
					AcquireSRWLockExclusive( &gSim.ReqSimulationLock );
					{
						// accumulate this, so we remember what we asked for 
						// and don't have to wake the thread for no reason
						// (even if we didn't do this, we wouldn't recompute because the simulator remembers what it computed)
						gSim.ReqCompute = ( RequestedComputation ) ( gSim.ReqCompute | nextReq );
					}
					ReleaseSRWLockExclusive( &gSim.ReqSimulationLock );

					if( gSim.hSimulationEvent )
						SetEvent( gSim.hSimulationEvent );
				}

				UI_QueuePaint( );
			}
		}
		else if( LOWORD( wParam ) == vars.uihidecomponents.message_id || LOWORD( wParam ) == vars.uihideliquidpurities.message_id || 
			LOWORD( wParam ) == vars.uihidevapourpurity.message_id || LOWORD( wParam ) == vars.uihiderecovery.message_id ) 
		{
			if( HIWORD( wParam ) == BN_CLICKED ) {
				UI_QueuePaint( );
			}
		}
		else if( LOWORD( wParam ) == vars.uivlle.message_id || LOWORD( wParam ) == vars.uidryorganics.message_id || LOWORD( wParam ) == vars.uipurewater.message_id ) 
		{
			if( HIWORD( wParam ) == BN_CLICKED ) {
				BOOL VLLE			= SendMessage( vars.uivlle.hwnd, BM_GETCHECK, 0, 0 )		== BST_CHECKED;
				BOOL dryOrganics	= SendMessage( vars.uidryorganics.hwnd, BM_GETCHECK, 0, 0 ) == BST_CHECKED;
				BOOL pureWater		= SendMessage( vars.uipurewater.hwnd, BM_GETCHECK, 0, 0 )	== BST_CHECKED;

				RequestedComputation reqcompute = CalcNextReqCompute( );
				AcquireSRWLockExclusive( &gSim.ReqSimulationLock );
				{
					gSim.ReqCompute = reqcompute;				// flush
					gSim.ReqVLLE	= VLLE;
					gSim.ReqDryOrganics = dryOrganics;
					gSim.ReqPureWater = pureWater;

					// request re-computation
					++gSim.ReqSimulation;
				}
				ReleaseSRWLockExclusive( &gSim.ReqSimulationLock );

				if( gSim.hSimulationEvent )
					SetEvent( gSim.hSimulationEvent );
			}
		}
	}
	break;

	default:
		break;
	}

	return DefWindowProc(hWnd, message, wParam, lParam);
}

VOID UI_Entry( ) {

	ListConstruct( &gUI.Distillation.lines, sizeof( GraphLine* ) );
	ListConstruct( &gUI.VLE.lines, sizeof( GraphLine* ) );
	ListConstruct( &vars.pathPointList, sizeof( PointF ) );
	ListConstruct( &vars.pathRenderData, sizeof( LineRenderData ) );
	ListConstruct( &vars.GDIResources, sizeof( GdiplusBase* ) );

	InitGraphBounds( &gUI.Distillation.x,		L"Distilled weight%",	0.f, 100.f );
	InitGraphBounds( &gUI.Distillation.y,		L"T °C",				0.f, 150.f );
	InitGraphBounds( &gUI.Distillation.altY,	L"Weight%",				0.f, 100.f );

	InitGraphBounds( &gUI.VLE.x,				L"Liquid/vapour mol%",	0.f, 100.f );
	InitGraphBounds( &gUI.VLE.y,				L"T °C",				0.f, 150.f );
	InitGraphBounds( &gUI.VLE.altY,				NULL,					0.f, 0.f );		// disabled

	gUI.Distillation.rnumMissing = 0;
	gUI.VLE.rnumMissing = 0;

	vars.offscreen			= NULL;
	vars.ff_segoe			= NULL;
	vars.segoe_8			= NULL;
	vars.segoe_8_bold		= NULL;
	vars.segoe_dh			= NULL;
	vars.segoe_dh_bold		= NULL;
	vars.numUIElements		= 0;
	vars.blockEditMessage	= TRUE;		// remain blocked until all controls setup
	vars.drawVLE			= FALSE;
	vars.rawSelectedCOI		= -1;		// default to MVC

	// non-critical variables left uninitialised, will be computed once we setup the UI or hit paint
}

BOOL UI_Create( ) {
	gMain.pErrorMsg = TEXT( "UI error" );

	LOGFONT logfont;
	vars.hDefaultFont	= (HFONT) GetStockObject(DEFAULT_GUI_FONT);

	InitializeSRWLock( &gUI.Distillation.lock );
	InitializeSRWLock( &gUI.VLE.lock );

	// the lines have a fixed position in the list so overlaying is always consistent
	ListReserve( &gUI.Distillation.lines, LINE_DISTILLATION_COUNT, LIST_PRIORITY_BACK, FALSE );
	gUI.Distillation.lines.size = LINE_DISTILLATION_COUNT;

	ListReserve( &gUI.VLE.lines, LINE_VLE_COUNT, LIST_PRIORITY_BACK, FALSE );
	gUI.VLE.lines.size = LINE_VLE_COUNT;

	// mark empty
	memset( gUI.Distillation.lines.memory, 0, gUI.Distillation.lines.type * gUI.Distillation.lines.size );
	memset( gUI.VLE.lines.memory, 0, gUI.VLE.lines.type * gUI.VLE.lines.size );

	if( !GetObject(vars.hDefaultFont, sizeof(LOGFONT), &logfont) )
		return FALSE;

	vars.defaultFontSize.Width = abs( logfont.lfWidth );
	vars.defaultFontSize.Height = abs( logfont.lfHeight );

	{
		gMain.pErrorMsg		= TEXT( "Font error" );

		InitGDIResource( FontFamily, vars.ff_segoe, TEXT( "Segoe UI" ) );
		InitGDIResource( Font, vars.segoe_8, vars.ff_segoe, 10, FontStyleRegular, UnitPixel );
		InitGDIResource( Font, vars.segoe_8_bold, vars.ff_segoe, 10, FontStyleBold, UnitPixel );
		InitGDIResource( Font, vars.segoe_dh, vars.ff_segoe, vars.defaultFontSize.Height, FontStyleRegular, UnitPixel );
		InitGDIResource( Font, vars.segoe_dh_bold, vars.ff_segoe, vars.defaultFontSize.Height, FontStyleBold, UnitPixel );

		gMain.pErrorMsg		= TEXT( "Resource error" );

		REAL infoDashes[ ] = { 2, 1 };

		InitGDIResource( Pen, vars.pen_topWindowBar, Color( 255, 0, 0, 255 ) );
		InitGDIResource( Pen, vars.pen_InfoIdealDash, Color( 255, 40, 40, 40 ), 2.f );	vars.pen_InfoIdealDash->SetDashPattern( infoDashes, ARRAYSIZE( infoDashes ) );
		InitGDIResource( Pen, vars.pen_InfoUNIFACLine, Color( 255, 40, 40, 40 ), 2.f );
		InitGDIResource( SolidBrush, vars.brush_UIText, Color( 255, 40, 40, 40 ) );
		InitGDIResource( SolidBrush, vars.brush_componentText, Color( 200, 40, 40, 40 ) );
		InitGDIResource( SolidBrush, vars.brush_COIIsMVCText, Color( 200, 100, 100, 255 ) );
		InitGDIResource( SolidBrush, vars.brush_COIIsSelectedText, Color( 200, 0, 0, 255 ) );
		InitGDIResource( SolidBrush, vars.brush_componentListBg, Color( 80, 255, 200, 180 ) );
		InitGDIResource( Pen, vars.brush_componentListOutline, Color( 128, 40, 40, 40 ) );
		InitGDIResource( SolidBrush, vars.brush_legendText, Color( 255, 55, 96, 179 ) );
		InitGDIResource( SolidBrush, vars.brush_warningText, Color( 255, 255, 0, 0 ) );

		InitGDIResource( Pen, vars.pen_axis, Color( 255, 0, 0, 255 ) );
		InitGDIResource( SolidBrush, vars.brush_axisArrow, Color(255, 0, 0, 255) );
		InitGDIResource( Pen, vars.pen_denomLineBold, Color( 128, 40, 40, 40 ) );
		InitGDIResource( Pen, vars.pen_denomLineNormal, Color( 64, 40, 40, 40 ) );
		InitGDIResource( Pen, vars.pen_denomNotch, Color( 255, 0, 0, 255 ) );
		InitGDIResource( SolidBrush, vars.brush_notchValue, Color( 255, 40, 40, 40 ) );

		REAL idealLineDashes[ ] = { 5, 6, 5, 5 };		// (multiplied by pen width)
		
		InitGDIResource( Pen, vars.pen_idealT, Color( 255, 31, 119, 180 ), 2.f );				vars.pen_idealT->SetDashPattern( idealLineDashes, ARRAYSIZE( idealLineDashes ) );
		InitGDIResource( Pen, vars.pen_idealxWt, Color( 255, 217, 95, 2 ), 2.f );				vars.pen_idealxWt->SetDashPattern( idealLineDashes, ARRAYSIZE( idealLineDashes ) );
		InitGDIResource( Pen, vars.pen_idealyWt, Color( 255, 107, 174, 214 ), 2.f );				vars.pen_idealyWt->SetDashPattern( idealLineDashes, ARRAYSIZE( idealLineDashes ) );
		InitGDIResource( Pen, vars.pen_idealRecovery, Color( 255, 44, 160, 44 ), 2.f );			vars.pen_idealRecovery->SetDashPattern( idealLineDashes, ARRAYSIZE( idealLineDashes ) );
		InitGDIResource( Pen, vars.pen_idealDistillateWt, Color( 255, 253, 174, 107 ), 2.f );	vars.pen_idealDistillateWt->SetDashPattern( idealLineDashes, ARRAYSIZE( idealLineDashes ) );
		InitGDIResource( Pen, vars.pen_idealVLEx, Color( 255, 217, 95, 90 ), 2.f );				vars.pen_idealVLEx->SetDashPattern( idealLineDashes, ARRAYSIZE( idealLineDashes ) );
		InitGDIResource( Pen, vars.pen_idealVLEy, Color( 255, 70, 140, 214 ), 2.f );				vars.pen_idealVLEy->SetDashPattern( idealLineDashes, ARRAYSIZE( idealLineDashes ) );

		InitGDIResource( Pen, vars.pen_UNIFACT, Color( 255, 31, 119, 180 ), 2.f );
		InitGDIResource( Pen, vars.pen_UNIFACxWt, Color( 255, 217, 95, 2 ), 2.f );
		InitGDIResource( Pen, vars.pen_UNIFACyWt, Color( 255, 107, 174, 214 ), 2.f );
		InitGDIResource( Pen, vars.pen_UNIFACRecovery, Color( 255, 44, 160, 44 ), 2.f );
		InitGDIResource( Pen, vars.pen_UNIFACDistillateWt, Color( 255, 253, 174, 107 ), 2.f );
		InitGDIResource( Pen, vars.pen_UNIFACVLEx, Color( 255, 217, 95, 90 ), 2.f );
		InitGDIResource( Pen, vars.pen_UNIFACVLEy, Color( 255, 70, 140, 214 ), 2.f );

		InitGDIResource( GraphicsPath, vars.path_Lines );

		gMain.pErrorMsg		= TEXT( "UI error" );

		vars.pen_lineLookup[ IDEAL_SIM_T ] = vars.pen_idealT;
		vars.pen_lineLookup[ IDEAL_SIM_COI_XWT ] = vars.pen_idealxWt;
		vars.pen_lineLookup[ IDEAL_SIM_COI_YWT ] = vars.pen_idealyWt;
		vars.pen_lineLookup[ IDEAL_SIM_COI_RECOVERY ] = vars.pen_idealRecovery;
		vars.pen_lineLookup[ IDEAL_SIM_COI_DSTLWT ] = vars.pen_idealDistillateWt;
		vars.pen_lineLookup[ IDEAL_VLE_T_Xa ] = vars.pen_idealVLEx;
		vars.pen_lineLookup[ IDEAL_VLE_T_Xb ] = vars.pen_idealVLEx;
		vars.pen_lineLookup[ IDEAL_VLE_T_Ya ] = vars.pen_idealVLEy;
		vars.pen_lineLookup[ IDEAL_VLE_T_Yb ] = vars.pen_idealVLEy;

		vars.pen_lineLookup[ UNIFAC_SIM_T ] = vars.pen_UNIFACT;
		vars.pen_lineLookup[ UNIFAC_SIM_COI_XWT ] = vars.pen_UNIFACxWt;
		vars.pen_lineLookup[ UNIFAC_SIM_COI_YWT ] = vars.pen_UNIFACyWt;
		vars.pen_lineLookup[ UNIFAC_SIM_COI_RECOVERY ] = vars.pen_UNIFACRecovery;
		vars.pen_lineLookup[ UNIFAC_SIM_COI_DSTLWT ] = vars.pen_UNIFACDistillateWt;
		vars.pen_lineLookup[ UNIFAC_VLE_T_Xa ] = vars.pen_UNIFACVLEx;
		vars.pen_lineLookup[ UNIFAC_VLE_T_Xb ] = vars.pen_UNIFACVLEx;
		vars.pen_lineLookup[ UNIFAC_VLE_T_Ya ] = vars.pen_UNIFACVLEy;
		vars.pen_lineLookup[ UNIFAC_VLE_T_Yb ] = vars.pen_UNIFACVLEy;
	}

	{
		if( !CreateUIElement( &vars.uicomponent, UI_DROPDOWN, 10, 24, 200, 400, NULL ) )
			return FALSE;

		UINT i, count;
		count = ListSize( &gSim.Indexed );

		for( i=0; i<count; ++i ) {
			IndexedComponent* indexed = ListPtr( IndexedComponent, &gSim.Indexed, i );
			SendMessageW( vars.uicomponent.hwnd, CB_ADDSTRING, 0, ( LPARAM ) indexed->name.str );		// always WCHAR
		}
		SendMessage( vars.uicomponent.hwnd, CB_SETCURSEL, 0, 0 );
	}

	{
		COMBOBOXINFO info;
		info.cbSize = sizeof(info);
		if( !GetComboBoxInfo( vars.uicomponent.hwnd, &info ) )
			return FALSE;

		if( !CreateUIElement( &vars.uiweight, UI_EDIT, vars.uicomponent.x + vars.uicomponent.w + DefLGap, vars.uicomponent.y, 60, 6+abs( info.rcItem.bottom - info.rcItem.top ), TEXT( "0" ) ) )
			return FALSE;		// the +6 doesn't make sense - thanks win32

		if( !CreateUIElement( &vars.uiweightspin, UI_SPIN_ARROWS, 0,0,0,0, NULL ) )
			return FALSE;
		SendMessage( vars.uiweightspin.hwnd, UDM_SETBUDDY, ( WPARAM ) vars.uiweight.hwnd, 0 );
		SendMessage( vars.uiweightspin.hwnd, UDM_SETRANGE, 0, MAKELPARAM( 100, 0 ) );
	}

	{
		if( !CreateUIElement( &vars.uibalance, UI_BUTTON, vars.uiweight.x + vars.uiweight.w + DefLGap, vars.uiweight.y, 60, vars.uiweight.h, TEXT( "Balance" ) ) )
			return FALSE;
	}

	{
		if( !CreateUIElement( &vars.uicoi, UI_BUTTON, vars.uibalance.x + vars.uibalance.w + DefLGap, vars.uibalance.y, vars.uibalance.w, vars.uibalance.h, TEXT( "Analyse" ) ) )
			return FALSE;
	}

	{
		if( !CreateUIElement( &vars.uipressure, UI_EDIT, vars.uicoi.x + vars.uicoi.w + DefLGap * 4, vars.uicoi.y, vars.uiweight.w, vars.uiweight.h, TEXT( "100" ) ) )
			return FALSE;		// inclusivity means +1 needed to height calc?
		vars.uipressure.custom_data = 100;

		if( !CreateUIElement( &vars.uipressurespin, UI_SPIN_ARROWS, 0,0,0,0, NULL ) )
			return FALSE;
		SendMessage( vars.uipressurespin.hwnd, UDM_SETBUDDY, ( WPARAM ) vars.uipressure.hwnd, 0 );
		SendMessage( vars.uipressurespin.hwnd, UDM_SETRANGE, 0, MAKELPARAM( 300, 1 ) );
	}

	{
		if( !CreateUIElement( &vars.uiplates, UI_EDIT, vars.uipressure.x + vars.uipressure.w + DefLGap, vars.uipressure.y, vars.uipressure.w, vars.uipressure.h, TEXT( "0" ) ) )
			return FALSE;		// inclusivity means +1 needed to height calc?
		vars.uiplates.custom_data = 0;

		if( !CreateUIElement( &vars.uiplatespin, UI_SPIN_ARROWS, 0,0,0,0, NULL ) )
			return FALSE;
		SendMessage( vars.uiplatespin.hwnd, UDM_SETBUDDY, ( WPARAM ) vars.uiplates.hwnd, 0 );
		SendMessage( vars.uiplatespin.hwnd, UDM_SETRANGE, 0, MAKELPARAM( 10, 0 ) );
	}

	{
		if( !CreateUIElement( &vars.uitoggleview, UI_BUTTON, vars.uiplates.x + vars.uiplates.w + DefLGap, vars.uiplates.y, vars.uibalance.w, vars.uiplates.h, TEXT( "VLE/sim" ) ) )
			return FALSE;
	}

#define UIAllign( EntryAbove )	EntryAbove.x, EntryAbove.y + EntryAbove.h, EntryAbove.w, EntryAbove.h

	{
		if( !CreateUIElement( &vars.uihidecomponents, UI_CHECKBOX, vars.uitoggleview.x + vars.uitoggleview.w + DefLGap * 4, DefSGap*2, 140, vars.uitoggleview.h - 2, TEXT( "Hide modelled?" ) ) )
			return FALSE;
		if( !CreateUIElement( &vars.uihideunifac, UI_CHECKBOX, UIAllign( vars.uihidecomponents ), TEXT( "Hide UNIFAC?" ) ) )
			return FALSE;
		if( !CreateUIElement( &vars.uihideideal, UI_CHECKBOX, UIAllign( vars.uihideunifac ), TEXT( "Hide ideal solution?" ) ) )
			return FALSE;
	}

	{
		if( !CreateUIElement( &vars.uivlle, UI_CHECKBOX, vars.uihidecomponents.x + vars.uihidecomponents.w + DefLGap, vars.uihidecomponents.y, vars.uihidecomponents.w, vars.uihidecomponents.h, TEXT( "Model LLE?" ) ) )
			return FALSE;
		if( !CreateUIElement( &vars.uidryorganics, UI_CHECKBOX, UIAllign( vars.uivlle ), TEXT( "Dry organic phase?" ) ) )
			return FALSE;
		if( !CreateUIElement( &vars.uipurewater, UI_CHECKBOX, UIAllign( vars.uidryorganics ), TEXT( "Pure water phase?" )  ) )
			return FALSE;
	}

	{
		if( !CreateUIElement( &vars.uihideliquidpurities, UI_CHECKBOX, vars.uivlle.x + vars.uivlle.w + DefLGap, vars.uivlle.y, vars.uivlle.w, vars.uivlle.h, TEXT( "Hide liquid purities?" ) ) )
			return FALSE;
		if( !CreateUIElement( &vars.uihidevapourpurity, UI_CHECKBOX, UIAllign( vars.uihideliquidpurities ), TEXT( "Hide vapour purity?" ) ) )
			return FALSE;
		if( !CreateUIElement( &vars.uihiderecovery, UI_CHECKBOX, UIAllign( vars.uihidevapourpurity ), TEXT( "Hide recovery?" )  ) )
			return FALSE;
	}
#undef UIAllign

	SendMessage( vars.uihideliquidpurities.hwnd, BM_SETCHECK, BST_CHECKED, 0 );
	SendMessage( vars.uihidevapourpurity.hwnd, BM_SETCHECK, BST_CHECKED, 0 );
	SendMessage( vars.uihiderecovery.hwnd, BM_SETCHECK, BST_CHECKED, 0 );

	// start as greyed out until water and organics are added
	EnableWindow( vars.uidryorganics.hwnd, FALSE );
	EnableWindow( vars.uipurewater.hwnd, FALSE );

	// allow edit to respond to user inputs
	vars.blockEditMessage = FALSE;
	gMain.pErrorMsg = NULL;
	return TRUE;
}

VOID UI_Shutdown( ) {

	UINT i, count;

	count = ListSize( &vars.GDIResources );
	for( i=0; i<count; ++i ) {
		GdiplusBase* elem = *ListPtr( GdiplusBase*, &vars.GDIResources, count-i-1 );		// do it in reverse order, just in case later resources depend on earlier ones, etc
		delete elem;
	}

	ListDeallocate( &gUI.Distillation.lines );
	ListDeallocate( &gUI.VLE.lines );
	ListDeallocate( &vars.pathPointList );
	ListDeallocate( &vars.pathRenderData );
	ListDeallocate( &vars.GDIResources );

	// the only GDI resource that's not automatically deleted
	delete vars.offscreen;
}

VOID UI_QueuePaint( ) {
	InvalidateRect( gMain.hParentWnd, NULL, FALSE );
}
