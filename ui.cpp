#include "ui.h"
#include "unifac.h"

#include <commctrl.h>
#include <gdiplus.h>
using namespace Gdiplus;

#ifdef SUPPRESS_WARNINGS
#pragma warning( disable : 4244 )		// '=': conversion from 'double' to 'FLOAT', possible loss of data
#pragma warning( disable : 4389 )		// '==': signed/unsigned mismatch
#pragma warning( disable : 4018 )		// '<': signed/unsigned mismatch
#pragma warning( disable : 4267 )		// 'initializing': conversion from 'size_t' to 'UINT', possible loss of data
#pragma warning( disable : 4312 )		// 'type cast': conversion from 'INT' to 'HMENU' of greater size
#endif

/// globals
GraphPaper Distillation;
GraphPaper VLE;
INT rawSelectedCOI;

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

#define AssignGDIResource( GDIType, StaticPtr, ... )					\
	StaticPtr = new GDIType( __VA_ARGS__ );								\
	ListPushBack( &GDIResources, 32, LIST_PRIORITY_BACK, &StaticPtr )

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

static Size			defaultFontSize;
static Size			windowSize;
static Graphics*	graphics;
static Bitmap*		offscreen;			// not in the usual GDI resource list
static HFONT		hDefaultFont;
static List			GDIResources;		// GdiplusBase*; Pens, Brushes, Fonts, etc

static UIElement	uicomponent;		// dropdown for components
static UIElement	uiweight;			// the edit for the wt%
static UIElement	uiweightspin;		// updown arrows, for refinement of the wt%
static UIElement	uibalance;			// makes the selected component the balance
static UIElement	uicoi;				// makes the selected component the component of interest
static UIElement	uipressure;			// [gap] then pressure in kPa
static UIElement	uipressurespin;		// updown arrows
static UIElement	uiplates;			// extra plates
static UIElement	uiplatespin;		// updown arrows
static UIElement	uitoggleview;		// toggle between distillation simulation and VLE data

static UIElement	uihidecomponents;	// hide the list of modelled components
static UIElement	uihideunifac;		// show unifac model
static UIElement	uihideideal;		// show ideal solution model

static UIElement	uihideliquidpurities;	// residue and distillate purity
static UIElement	uihidevapourpurity;	// immediate vapour purity
static UIElement	uihiderecovery;		// total COI recovery

static UINT			numUIElements;	
static BOOL			blockEditMessage;	// stop any edit callbacks
static BOOL			drawVLE;			// if false (default), draw distillation simulation
static List			pathPointList;		// PointF; used when converting axis space to screen space
static List			pathRenderData;		// LineRenderData
static MissingInteraction missingInteractions[ MAX_MISSING_INTERACTIONS ];
static UINT			numMissingInteractions;

#define DefLGap (8)		// usually x values
#define DefSGap (2)		// usually y

// dynamically allocated
static FontFamily* ff_segoe;
static Font* segoe_8;
static Font* segoe_8_bold;
static Font* segoe_dh;
static Font* segoe_dh_bold;

// around the UI/legend
static Pen*			pen_topWindowBar;
static Pen*			pen_InfoIdealDash;
static Pen*			pen_InfoUNIFACLine;
static SolidBrush*	brush_UIText;
static SolidBrush*  brush_componentText;
static SolidBrush*  brush_COIIsMVCText;
static SolidBrush*  brush_COIIsSelectedText;
static SolidBrush*  brush_componentListBg;
static Pen*			brush_componentListOutline;
static SolidBrush*  brush_legendText;
static SolidBrush*	brush_warningText;

// axis and grid lines
static Pen*			pen_axis;
static SolidBrush*	brush_axisArrow;
static Pen*			pen_denomLineBold;
static Pen*			pen_denomLineNormal;
static Pen*			pen_denomNotch;
static SolidBrush*	bruch_notchValue;

// ideal solution
static Pen*			pen_idealT;
static Pen*			pen_idealxWt;
static Pen*			pen_idealyWt;
static Pen*			pen_idealRecovery;
static Pen*			pen_idealDistillateWt;
static Pen*			pen_idealVLEx;
static Pen*			pen_idealVLEy;

// UNIFAC
static Pen*			pen_UNIFACT;
static Pen*			pen_UNIFACxWt;
static Pen*			pen_UNIFACyWt;
static Pen*			pen_UNIFACRecovery;
static Pen*			pen_UNIFACDistillateWt;
static Pen*			pen_UNIFACVLEx;
static Pen*			pen_UNIFACVLEy;

// for both UNIFAC and ideal solution
static GraphicsPath* path_Lines;
static Pen*			pen_lineLookup[ LINE_COMPLEMENT ];

RequestedComputation CalcNextReqCompute( ) {
	UINT req = COMPUTE_NONE;

	if( SendMessage( uihideideal.hwnd, BM_GETCHECK, 0, 0 ) != BST_CHECKED )
		req |= drawVLE ? COMPUTE_IDEAL_VLE : COMPUTE_IDEAL_SIMULATION;
	if( SendMessage( uihideunifac.hwnd, BM_GETCHECK, 0, 0 ) != BST_CHECKED )
		req |= drawVLE ? COMPUTE_UNIFAC_VLE : COMPUTE_UNIFAC_SIMULATION;

	return ( RequestedComputation ) req;
}

static BOOL CreateUIElement( UIElement* element, UIElementType type, INT x, INT y, INT w, INT h, LPCTCHAR optWindowText ) {
	
	element->message_id = 1000 + numUIElements;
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
		x, y, w, h, hParentWnd, (HMENU) element->message_id, hInstanceApp, NULL );

	++numUIElements;

	if( element->hwnd != NULL ) {
		SendMessage( element->hwnd, WM_SETFONT, ( WPARAM ) hDefaultFont, TRUE );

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

	SmoothingMode oldSmoothing = graphics->GetSmoothingMode( );
	graphics->SetSmoothingMode( SmoothingModeAntiAlias );
	graphics->FillPolygon( brush, points, ARRAYSIZE( points ) );
	graphics->SetSmoothingMode( oldSmoothing );
}

static VOID BuildGraphLines( GraphPaper* graph ) {

	ListClearMaintainAlloc( &pathPointList, LIST_PRIORITY_BACK );
	ListClearMaintainAlloc( &pathRenderData, LIST_PRIORITY_BACK );

	FLOAT fRawMin, fRawMax;
	fRawMin = FLT_MAX;
	fRawMax = -FLT_MAX;

	// handle synced operations first (the lines)
	AcquireSRWLockShared( &graph->lock );
	{
		// (also, this is synced)
		numMissingInteractions = graph->rnumMissing;

		if( numMissingInteractions > 0 ) {
			UINT clampedMissing = numMissingInteractions;
			if( clampedMissing > ARRAYSIZE( graph->rmissing ) )
				clampedMissing = ARRAYSIZE( graph->rmissing );

			memcpy_s( missingInteractions, sizeof( missingInteractions ), graph->rmissing, sizeof( MissingInteraction ) * clampedMissing );
		}

		UINT gl, glcount;
		List* lines, *points;
		GraphLine* line;

		lines = &graph->lines;
		glcount = ListSize( lines );

		ListReserve( &pathRenderData, glcount, LIST_PRIORITY_BACK, FALSE );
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
				shouldDraw = SendMessage( uihideliquidpurities.hwnd, BM_GETCHECK, 0, 0 ) != BST_CHECKED;
				break;

			case IDEAL_SIM_COI_YWT:
			case UNIFAC_SIM_COI_YWT:
				shouldDraw = SendMessage( uihidevapourpurity.hwnd, BM_GETCHECK, 0, 0 ) != BST_CHECKED;
				break;

			case IDEAL_SIM_COI_RECOVERY:
			case UNIFAC_SIM_COI_RECOVERY:
				shouldDraw = SendMessage( uihiderecovery.hwnd, BM_GETCHECK, 0, 0 ) != BST_CHECKED;
				break;

			default:
				break;
			};

			if( shouldDraw ) {
				// second test
				if( id >= IDEAL_START && id <= IDEAL_END ) {
					shouldDraw = SendMessage( uihideideal.hwnd, BM_GETCHECK, 0, 0 ) != BST_CHECKED;
				}
				else if( id >= UNIFAC_START && id <= UNIFAC_END ) {
					shouldDraw = SendMessage( uihideunifac.hwnd, BM_GETCHECK, 0, 0 ) != BST_CHECKED;
				}
			}

			if( line->altYAxis )
				setMinMax = FALSE;

			// now do the work we have marked

			if( shouldDraw ) {
				// for this line, record the start and end position in the point list
				tmpRender.startIndex	= ListSize( &pathPointList );
				tmpRender.count			= count;
				tmpRender.pen			= pen_lineLookup[ id ];
				tmpRender.renderOnAltYAxis = line->altYAxis;

				// set aside needed space in point list
				ListReserve( &pathPointList, pathPointList.size + count, LIST_PRIORITY_BACK, FALSE );
				pathPointList.size += count;

				// now copy it over
				// we do this so the simulation thread doesn't hang while waiting for us to draw lines - minimise time spent in this lock
				memcpy_s( ListPtr( PointF, &pathPointList, tmpRender.startIndex ), count * sizeof( PointF ), 
					ListPtr( PointF, points, 0 ), count * sizeof( PointF ) );

				ListPushBack( &pathRenderData, 4, LIST_PRIORITY_BACK, &tmpRender );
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
		if( drawVLE ) {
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
	PointF topLeft		( uicomponent.x + DefLGap*3.5f, uipressure.y + uipressure.h + DefLGap );
	PointF bottomRight	( windowSize.Width - ( topLeft.X - arrowSize ), windowSize.Height - topLeft.X );
	// new change: take off arrow size here, so there's not so much whitespace
	// new change: needed because the 'equal gap' is done based off the arrow tip, not the axis itself

	PointF bottomLeft	( topLeft.X, bottomRight.Y );
	PointF topRight		( bottomRight.X, topLeft.Y );

	// draw the primary x and y axis
	{
		graphics->DrawLine( pen_axis, bottomLeft, topLeft );
		graphics->DrawLine( pen_axis, bottomLeft, bottomRight );

		DrawAxisArrow( brush_axisArrow, &topLeft, arrowSize, FALSE );
		DrawAxisArrow( brush_axisArrow, &bottomRight, arrowSize, TRUE );
	}

	// set where the components list will draw
	informationPoint->X = topLeft.X + arrowSize;
	informationPoint->Y = topLeft.Y + arrowSize;

	// now trim the values in a bit so the maximum x/y values aren't on the arrow

	topLeft.Y += ( arrowSize + DefLGap );
	topRight.X -= ( arrowSize + DefLGap );
	bottomRight.X -= ( arrowSize + DefLGap );

	GraphPaper* graph = ( drawVLE ) ? ( &VLE ) : ( &Distillation );
	BuildGraphLines( graph );

	// if wanted, draw the alternative y axis line
	// this is down here because it looks weird if it uses the untrimmed bottomRight/topRight
	CONST BOOL useAltYAxis = graph->altY.rawMin != graph->altY.rawMax;
	if( useAltYAxis ) {
		graphics->DrawLine( pen_axis, bottomRight, topRight );
		DrawAxisArrow( brush_axisArrow, &topRight, arrowSize, FALSE );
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
					graphics->DrawLine( useBold ? ( pen_denomLineBold ) : ( pen_denomLineNormal ), lineStart, lineEnd );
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

			graphics->DrawLine( pen_denomNotch, notchStart, notchEnd );

			// if we're drawing horizontal lines and using the alt axis, draw the notch
			if( useAltYAxis && isProgressingVertically ) {
				FLOAT oldSX, oldEX;
				oldSX = notchStart.X;
				oldEX = notchEnd.X;

				notchStart.X += altAxisShift;		// shift to y axis on the right side of the page
				notchEnd.X += altAxisShift;

				graphics->DrawLine( pen_denomNotch, notchStart, notchEnd );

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
			graphics->MeasureString( buffer, len, segoe_dh, layoutRect, &boundingBox );

			if( !isProgressingVertically ) {
				notchStart.X -= boundingBox.Width*0.5f;
			}
			else {
				notchStart.Y -= boundingBox.Height*0.5f;
				notchStart.X -= boundingBox.Width;
			}

			graphics->DrawString( buffer, len, segoe_dh, notchStart, bruch_notchValue );

			// finally, do the value for the alt y axis
			// don't draw the minimum (i=0) since it will overlap with the axis arrow (bottom right)
			if( useAltYAxis && isProgressingVertically && ( i>0 ) ) {
				notchEnd.X = lineEnd.X + arrowSize*0.5f;
				notchEnd.Y = notchStart.Y;		// already alligned

				value = graph->altY.smin + i * graph->altY.step;
				swprintf_s( buffer, ARRAYSIZE( buffer ), L"%g", value );

				graphics->DrawString( buffer, -1, segoe_dh, notchEnd, bruch_notchValue );
			}
		}
	}

	// finally, draw the axis labels
	if( graph->x.label ) {
		PointF labelPoint( midPoint.X, windowSize.Height - ( DefSGap + segoe_dh_bold->GetHeight( graphics ) ) );

		INT len = wcslen( graph->x.label );
		graphics->MeasureString( graph->x.label, len, segoe_dh_bold, layoutRect, &boundingBox );

		// center about mid point
		labelPoint.X -= boundingBox.Width*0.5f;
		graphics->DrawString( graph->x.label, len, segoe_dh_bold, labelPoint, bruch_notchValue );
	}

	if( graph->y.label ) {
		GraphicsState state = graphics->Save( );
		PointF labelPoint( 0.f, midPoint.Y );

		graphics->TranslateTransform( labelPoint.X, labelPoint.Y );
		graphics->RotateTransform( -90.f );

		INT len = wcslen( graph->y.label );
		graphics->MeasureString( graph->y.label, len, segoe_dh_bold, layoutRect, &boundingBox );

		// the negative doesn't make sense to me here since 0 should give no clearance with the window border
		graphics->DrawString( graph->y.label, len, segoe_dh_bold, PointF( -boundingBox.Width*0.5f, -DefSGap ), bruch_notchValue );
		graphics->Restore( state );
	}

	if( graph->altY.label ) {
		GraphicsState state = graphics->Save( );
		PointF labelPoint( windowSize.Width, midPoint.Y );

		graphics->TranslateTransform( labelPoint.X, labelPoint.Y );
		graphics->RotateTransform( 90.f );

		INT len = wcslen( graph->altY.label );
		graphics->MeasureString( graph->altY.label, len, segoe_dh_bold, layoutRect, &boundingBox );

		graphics->DrawString( graph->altY.label, len, segoe_dh_bold, PointF( -boundingBox.Width*0.5f, 0.f ), bruch_notchValue );
		graphics->Restore( state );
	}

	// now we can finally draw the lines that we built earlier
	SmoothingMode prevSmoothing = graphics->GetSmoothingMode( );
	graphics->SetSmoothingMode( SmoothingModeAntiAlias );

	UINT rl, rlcount;
	LineRenderData* data;

	rlcount = ListSize( &pathRenderData );

	for( rl=0; rl<rlcount; ++rl ) {

		data = ListPtr( LineRenderData, &pathRenderData, rl );
		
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
			writePoint	= ListPtr( PointF, &pathPointList, start + i );
			tmpPoint	= *writePoint;
			tmpPoint.X	= FRemapExtrapolate( tmpPoint.X, minX, maxX, bottomLeft.X, bottomRight.X );
			tmpPoint.Y	= FRemapExtrapolate( tmpPoint.Y, minY, maxY, bottomLeft.Y, topLeft.Y );

			*writePoint = tmpPoint;
		}

		path_Lines->Reset( );
		path_Lines->AddLines( ListPtr( PointF, &pathPointList, start ), count );
		graphics->DrawPath( data->pen, path_Lines );
	}

	graphics->SetSmoothingMode( prevSmoothing );
}

static VOID DrawLegendItem( LPCWSTR text, UIElement* uibase, CONST Pen* linePen, PointF* colorPosL, PointF* colorPosR, PointF* textPos ) {
	
	colorPosL->Y = colorPosR->Y = uibase->y + uibase->h * 0.5f;
	textPos->Y	 = colorPosR->Y - segoe_dh_bold->GetHeight( graphics )*0.5f;

	graphics->DrawLine( linePen, *colorPosL, *colorPosR );
	graphics->DrawString( text, -1, segoe_dh_bold, *textPos, brush_legendText );
}

static VOID Paint( ) {
	graphics->Clear( Color( 255, 255, 255, 255 ) );
	graphics->SetTextRenderingHint( TextRenderingHintClearTypeGridFit );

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
		graphics->DrawLine( pen_topWindowBar, 0, 0, windowSize.Width, 0 );

		PointF      headerPoint( uicomponent.x, uicomponent.y - DefSGap - segoe_dh->GetHeight( graphics ) );
		LPCWSTR		string;
		INT stringLen;

		// above the component dropdown
		string = L"Component";		stringLen = wcslen( string );
		graphics->DrawString( string, stringLen, segoe_dh_bold, headerPoint, brush_UIText );

		// above the text input
		headerPoint.X = uiweight.x;
		string = L"Weight%";		stringLen = wcslen( string );
		graphics->DrawString( string, stringLen, segoe_dh_bold, headerPoint, brush_UIText );

		// pressure
		headerPoint.X = uipressure.x;
		string = L"P (kPa)";		stringLen = wcslen( string );
		graphics->DrawString( string, stringLen, segoe_dh_bold, headerPoint, brush_UIText );

		headerPoint.X = uiplates.x;
		string = L"Plates";		stringLen = wcslen( string );
		graphics->DrawString( string, stringLen, segoe_dh_bold, headerPoint, brush_UIText );

		// the little lines beside the checkboxes
		PointF lineStart, lineEnd;
		lineStart.X = uihideunifac.x - DefLGap * 3.f;
		lineEnd.X	= uihideunifac.x - DefLGap;

		lineStart.Y = lineEnd.Y = uihideunifac.y + ( uihideunifac.h - pen_InfoUNIFACLine->GetWidth( ) )*0.5f;
		graphics->DrawLine( pen_InfoUNIFACLine, lineStart, lineEnd );

		lineStart.Y = lineEnd.Y = uihideideal.y + ( uihideideal.h - pen_InfoIdealDash->GetWidth( ) )*0.5f;
		graphics->DrawLine( pen_InfoIdealDash, lineStart, lineEnd );

		PointF colorPosL, colorPosR, textPos;

		colorPosL.X = uihideliquidpurities.x + uihideliquidpurities.w + DefLGap * 4;
		colorPosR.X = colorPosL.X + DefLGap * 1.5f;
		textPos.X	= colorPosR.X + DefSGap;

		// draw the legend
		if( drawVLE ) {

			// liquid 
			// vapour

			DrawLegendItem( L"Liquid mol%", &uihideliquidpurities, pen_UNIFACVLEx, &colorPosL, &colorPosR, &textPos );
			DrawLegendItem( L"Vapour mol%", &uihidevapourpurity, pen_UNIFACVLEy, &colorPosL, &colorPosR, &textPos );
		}
		else {

			// reboiler		distillate
			// vapour		temperature
			// recovery

			DrawLegendItem( L"Residue purity", &uihideliquidpurities, pen_UNIFACxWt, &colorPosL, &colorPosR, &textPos );
			DrawLegendItem( L"Vapour purity", &uihidevapourpurity, pen_UNIFACyWt, &colorPosL, &colorPosR, &textPos );
			DrawLegendItem( L"Recovery", &uihiderecovery, pen_UNIFACRecovery, &colorPosL, &colorPosR, &textPos );

			FLOAT advance = 110.f + DefLGap;

			// next column
			colorPosL.X += advance;
			colorPosR.X += advance;
			textPos.X += advance;

			DrawLegendItem( L"Distillate purity", &uihideliquidpurities, pen_UNIFACDistillateWt, &colorPosL, &colorPosR, &textPos );
			DrawLegendItem( L"Head temperature", &uihidevapourpurity, pen_UNIFACT, &colorPosL, &colorPosR, &textPos );
		}
	}

	/*
		List all components
	*/
	if( SendMessage( uihidecomponents.hwnd, BM_GETCHECK, 0, 0 ) != BST_CHECKED )
	{
		PointF		namePoint( informationPoint.X, informationPoint.Y );
		PointF		weightPoint( uiweight.x, namePoint.Y );
		PointF		bpPoint( weightPoint.X - DefLGap, weightPoint.Y );		// (right alligned)
		PointF		missingInteractionPoint( uibalance.x, bpPoint.Y );

		IndexedComponent* indexed;
		INT weightSum, numDraw;

		count = ListSize( &Indexed );
		weightSum = 0;
		numDraw = 0;

		// for computing b.p.
		FLOAT P, lnP;
		P	= ReqSimP;
		lnP = LnPNotComputed;

		// for calculating balance value
		for( i=0; i<count; ++i ) {
			indexed = ListPtr( IndexedComponent, &Indexed,i );
			if( i==BalanceComponent ) {
				UNIFAC_CacheComponentBP( indexed, indexed->uit_bp, P, &lnP, InDegC );
				++numDraw;		// even at 0%, we draw the balance
				continue;
			}

			// again, the COI is always drawn, even at 0%
			if( indexed->input_weight > 0 || i==ReqCOI ) {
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

			componentHeight = segoe_8->GetHeight( graphics );
			balanceHeight	= segoe_8_bold->GetHeight( graphics );

			// draw the background
			{
				INT numBalance		= ( BalanceComponent >= 0 && BalanceComponent < count ) ? 1 : 0;
				INT numComponent	= numDraw - numBalance;

				RectF bgRect( namePoint.X, namePoint.Y, uiweight.x + uiweight.w - namePoint.X, 
					componentHeight * numComponent + balanceHeight * numBalance + DefSGap * ( numDraw - 1 ) );

				graphics->FillRectangle( brush_componentListBg, bgRect );
				graphics->DrawRectangle( pen_denomLineBold, bgRect );
			}

			for( i=0; i<count; ++i ) {
				indexed = ListPtr( IndexedComponent, &Indexed,i );

				// balance and COI always draw
				if( i==BalanceComponent ) {
					curweight = ( weightSum < 100 ) ? ( 100 - weightSum ) : 0;
				}
				else {
					curweight = indexed->input_weight;

					if( (curweight <= 0) && (i != ReqCOI) ) 
						continue;
				}

				// COI is blue
				if( i==ReqCOI ) {
					pbrush = ( i==rawSelectedCOI ) ? brush_COIIsSelectedText : brush_COIIsMVCText;
					pfont  = segoe_8_bold;
					addHeight = DefSGap + balanceHeight;
				}
				else {
					pbrush = brush_componentText;
					pfont  = segoe_8;
					addHeight = DefSGap + componentHeight;
				}

				// draw column of names, pure boiling points, and weights
				graphics->DrawString( indexed->name, -1, pfont, namePoint, pbrush );

				swprintf_s( buffer, ARRAYSIZE( buffer ), L"%d °C", ( ( INT ) roundf( indexed->uit_bp->bpDegC_Or_K ) ) );

				INT len = wcslen( buffer );
				graphics->MeasureString( buffer, len, pfont, layoutRect, &boundingBox );

				PointF tmpBpPoint = bpPoint;
				tmpBpPoint.X -= boundingBox.Width;

				graphics->DrawString( buffer, -1, pfont, tmpBpPoint, pbrush );

				swprintf_s( buffer, ARRAYSIZE( buffer ), L"%d%%", curweight );
				graphics->DrawString( buffer, -1, pfont, weightPoint, pbrush );

				if( i==BalanceComponent ) {
					LPCWSTR BAL = L"BAL";
					len = wcslen( BAL );

					graphics->MeasureString( BAL, len, segoe_8_bold, layoutRect, &boundingBox );

					PointF tmpCOIPoint( uiweight.x + uiweight.w, weightPoint.Y );
					tmpCOIPoint.X -= boundingBox.Width;

					graphics->DrawString( BAL, len, segoe_8_bold, tmpCOIPoint, pbrush );
				}

				// leave seperate for now
				namePoint.Y += addHeight;
				bpPoint.Y += addHeight;
				weightPoint.Y += addHeight;
			}

			if( numMissingInteractions > 0 ) {
				LPCWSTR warning = L"WARNING: missing main group interactions";
				INT len = wcslen( warning );

				graphics->DrawString( warning, len, segoe_8_bold, missingInteractionPoint, brush_warningText );
				missingInteractionPoint.Y += DefSGap + balanceHeight;

				for( i=0; i<numMissingInteractions; ++i ) {
					MissingInteraction* mi = missingInteractions + i;
					
					swprintf_s( buffer, ARRAYSIZE( buffer ), L"[%d with %d]", mi->mg1, mi->mg2 );
					graphics->DrawString( buffer, -1, segoe_8, missingInteractionPoint, brush_warningText );
					missingInteractionPoint.Y += DefSGap + componentHeight;
				}

				// indicate if we ran out of interactions to show
				if( numMissingInteractions > MAX_MISSING_INTERACTIONS ) {
					swprintf_s( buffer, ARRAYSIZE( buffer ), L"... %d omitted", numMissingInteractions - MAX_MISSING_INTERACTIONS );
					graphics->DrawString( buffer, -1, segoe_8_bold, missingInteractionPoint, brush_warningText );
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

	case IDEAL_VLE_T_X:			return 0;
	case UNIFAC_VLE_T_X:		return 1;

	case IDEAL_VLE_T_Y:			return 2;
	case UNIFAC_VLE_T_Y:		return 3;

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
		if( control == uihidecomponents.hwnd || control == uihideunifac.hwnd || control == uihideideal.hwnd ||
			control == uihideliquidpurities.hwnd || control == uihidevapourpurity.hwnd || control == uihiderecovery.hwnd ) 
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

		if( offscreen ) {
			Graphics _graphics( offscreen );
			graphics = &_graphics;

			Paint( );

			Graphics _flush( hdc );
			_flush.DrawImage( offscreen, 0, 0 );
		}

		EndPaint(hWnd, &ps);
	}	return 0;

	case WM_DESTROY:
		if( hSimulationThread != NULL ) {
			AcquireSRWLockExclusive( &ReqSimulationLock );
			{
				ReqSimulation = SIMULATION_PENDING_SHUTDOWN;
			}
			ReleaseSRWLockExclusive( &ReqSimulationLock );

			// 
			SetEvent( hSimulationEvent );
			WaitForSingleObject( hSimulationThread, INFINITE );
			CloseHandle( hSimulationThread );
			CloseHandle( hSimulationEvent );
			hSimulationEvent  = NULL;
			hSimulationThread = NULL;
		}

		PostQuitMessage(0);
		return 0;

	case WM_GETMINMAXINFO:
	{
		MINMAXINFO* mmi = (MINMAXINFO*)lParam;

		mmi->ptMinTrackSize.x = 1300;
		mmi->ptMinTrackSize.y = 580;
	}	return 0;

	case WM_SIZE:
		windowSize.Width	= LOWORD(lParam);
		windowSize.Height	= HIWORD(lParam);

		delete offscreen;
		offscreen = new Bitmap( windowSize.Width, windowSize.Height );
		break;

	case WM_COMMAND:
	{
		if( blockEditMessage )
			break;

		if( LOWORD( wParam ) == uiweight.message_id ) {
			if( HIWORD( wParam ) == EN_CHANGE ) {
				UI_QueuePaint( );

				TCHAR buffer[ 16 ];
				GetWindowText( uiweight.hwnd, buffer, 16 );

				if( buffer[ 0 ] == '\0' )
					break;

				BOOL translated;
				INT value = ( INT ) GetDlgItemInt( hWnd, uiweight.message_id, &translated, FALSE );

				if( translated ) {
					if( value < 0 || value > 100 ) {
						value = uiweight.custom_data;
						_stprintf_s( buffer, TEXT( "%d" ), value );

						// this doesn't get added to the message queue
						blockEditMessage = TRUE;
						SetWindowText( uiweight.hwnd, buffer );

						// move pointer to end so it doesn't jump around
						UINT len = _tcslen( buffer );
						SendMessage( uiweight.hwnd, EM_SETSEL, ( WPARAM )len, ( LPARAM )len );
						blockEditMessage = FALSE;
					}

					INT i = ( INT ) SendMessage( uicomponent.hwnd, CB_GETCURSEL, 0, 0 );
					if( i >= 0 && ((UINT)i) < ListSize( &Indexed ) ) {
						IndexedComponent* indexed	= ListPtr( IndexedComponent, &Indexed, i );
						BOOL changed = indexed->input_weight != value;

						if( changed ) {
							AcquireSRWLockExclusive( &ReqSimulationLock );

							indexed->input_weight  = value;
							UNIFAC_UpdateReqCOI( );
							ReqCompute = CalcNextReqCompute( );		// flush

							// request re-computation
							++ReqSimulation;
							ReleaseSRWLockExclusive( &ReqSimulationLock );
						}

						if( changed && hSimulationEvent )
							SetEvent( hSimulationEvent );
					}

					uiweight.custom_data = value;
				}
			}
		}
		else if( LOWORD( wParam ) == uicomponent.message_id ) {
			if ( HIWORD(wParam) == CBN_SELCHANGE ) {

				INT i = ( INT ) SendMessage( uicomponent.hwnd, CB_GETCURSEL, 0, 0 );
				if( i >= 0 && i < ListSize( &Indexed ) ) {
					IndexedComponent* indexed	= ListPtr( IndexedComponent, &Indexed, i );
					blockEditMessage = TRUE;

					TCHAR buffer[ 16 ];
					_stprintf_s( buffer, TEXT( "%d" ), indexed->input_weight );
					SetWindowText( uiweight.hwnd, buffer );

					// also set this, since we aren't calling the message
					uiweight.custom_data = indexed->input_weight;
					EnableWindow( uiweight.hwnd, ( i != BalanceComponent ) );
					EnableWindow( uiweightspin.hwnd, ( i != BalanceComponent )  );
					blockEditMessage = FALSE;
				}
			}
		}
		else if( LOWORD( wParam ) == uiweightspin.message_id ) {
			
		}
		else if( LOWORD( wParam ) == uibalance.message_id ) {
			if( HIWORD( wParam ) == BN_CLICKED ) {

				// mark the component as the balance one
				INT i = ( INT ) SendMessage( uicomponent.hwnd, CB_GETCURSEL, 0, 0 );
				if( i >= 0 && i < ListSize( &Indexed ) ) {
					AcquireSRWLockExclusive( &ReqSimulationLock );
					if(  BalanceComponent != i ) 
						 BalanceComponent = i;
					else BalanceComponent = -1;		// toggle off

					UNIFAC_UpdateReqCOI( );
					ReqCompute = CalcNextReqCompute( );		// flush

					++ReqSimulation;
					ReleaseSRWLockExclusive( &ReqSimulationLock );

					if( hSimulationEvent )
						SetEvent( hSimulationEvent );

					// mark this not relevant
					EnableWindow( uiweight.hwnd, !( BalanceComponent == i ) );
					EnableWindow( uiweightspin.hwnd, !( BalanceComponent == i ) );
					UI_QueuePaint( );
				}
			}
		}
		else if( LOWORD( wParam ) == uicoi.message_id ) {
			if( HIWORD( wParam ) == BN_CLICKED ) {

				// mark the component as the COI
				INT i = ( INT ) SendMessage( uicomponent.hwnd, CB_GETCURSEL, 0, 0 );
				if( i >= 0 && i < ListSize( &Indexed ) ) {
					AcquireSRWLockExclusive( &ReqSimulationLock );
					if( rawSelectedCOI != i ) 
						rawSelectedCOI = i;
					else rawSelectedCOI = -1;		// toggle off (default to MVC)

					UNIFAC_UpdateReqCOI( );
					ReqCompute = CalcNextReqCompute( );		// flush

					++ReqSimulation;				// even though simulation didn't change, have to recompute everything
					ReleaseSRWLockExclusive( &ReqSimulationLock );

					if( hSimulationEvent )
						SetEvent( hSimulationEvent );

					UI_QueuePaint( );
				}
			}
		}
		else if( LOWORD( wParam ) == uipressure.message_id ) {
			if( HIWORD( wParam ) == EN_CHANGE ) {
				TCHAR buffer[ 16 ];
				GetWindowText( uipressure.hwnd, buffer, 16 );

				if( buffer[ 0 ] == '\0' )
					break;

				BOOL translated;
				INT value = GetDlgItemInt( hWnd, uipressure.message_id, &translated, FALSE );

				if( translated ) {
					if( value < 1 || value > 300 ) {
						value = uipressure.custom_data;
						_stprintf_s( buffer, TEXT( "%d" ), value );

						// this doesn't get added to the message queue
						blockEditMessage = TRUE;
						SetWindowText( uipressure.hwnd, buffer );

						// move pointer to end so it doesn't jump around
						UINT len = _tcslen( buffer );
						SendMessage( uipressure.hwnd, EM_SETSEL, ( WPARAM )len, ( LPARAM )len );
						blockEditMessage = FALSE;
					}

					if( value != uipressure.custom_data ) {
						AcquireSRWLockExclusive( &ReqSimulationLock );
						{
							UNIFAC_UpdateReqCOI( );		// pretty unlikely, but volatility can flip so better re-check
							ReqCompute = CalcNextReqCompute( );		// flush
							ReqSimP = value;

							// request re-computation
							++ReqSimulation;
						}
						ReleaseSRWLockExclusive( &ReqSimulationLock );

						if( hSimulationEvent )
							SetEvent( hSimulationEvent );
					}

					uipressure.custom_data = value;
				}

				UI_QueuePaint( );
			}
		}
		else if( LOWORD( wParam ) == uiplates.message_id ) {
			if( HIWORD( wParam ) == EN_CHANGE ) {
				TCHAR buffer[ 16 ];
				GetWindowText( uiplates.hwnd, buffer, 16 );

				if( buffer[ 0 ] == '\0' )
					break;

				BOOL translated;
				INT value = GetDlgItemInt( hWnd, uiplates.message_id, &translated, FALSE );

				if( translated ) {
					if( value < 0 || value > 10 ) {
						value = uiplates.custom_data;
						_stprintf_s( buffer, TEXT( "%d" ), value );

						// this doesn't get added to the message queue
						blockEditMessage = TRUE;
						SetWindowText( uiplates.hwnd, buffer );

						// move pointer to end so it doesn't jump around
						UINT len = _tcslen( buffer );
						SendMessage( uiplates.hwnd, EM_SETSEL, ( WPARAM )len, ( LPARAM )len );
						blockEditMessage = FALSE;
					}

					if( value != uiplates.custom_data ) {
						AcquireSRWLockExclusive( &ReqSimulationLock );
						{
							ReqCompute = CalcNextReqCompute( );		// flush
							ReqPlates = 1 + value;					// the UI element is extra plates, so it starts at zero

							// request re-computation
							++ReqSimulation;
						}
						ReleaseSRWLockExclusive( &ReqSimulationLock );

						if( hSimulationEvent )
							SetEvent( hSimulationEvent );
					}

					uiplates.custom_data = value;
				}

				UI_QueuePaint( );
			}
		}
		else if( LOWORD( wParam ) == uipressurespin.message_id ) {
		}
		else if( LOWORD( wParam ) == uitoggleview.message_id || LOWORD( wParam ) == uihideunifac.message_id || LOWORD( wParam ) == uihideideal.message_id ) {
			if( HIWORD( wParam ) == BN_CLICKED ) {

				if( LOWORD( wParam ) == uitoggleview.message_id ) {
					drawVLE = !drawVLE;

					EnableWindow( uihideliquidpurities.hwnd, !drawVLE );
					EnableWindow( uihidevapourpurity.hwnd, !drawVLE );
					EnableWindow( uihiderecovery.hwnd, !drawVLE );
				}

				RequestedComputation nextReq = CalcNextReqCompute( );
				if( ( nextReq & ReqCompute ) != nextReq ) {
					
					// if we didn't already ask for this, wake the thread
					AcquireSRWLockExclusive( &ReqSimulationLock );
					{
						// accumulate this, so we remember what we asked for 
						// and don't have to wake the thread for no reason
						// (even if we didn't do this, we wouldn't recompute because the simulator remembers what it computed)
						ReqCompute = ( RequestedComputation ) ( ReqCompute | nextReq );
					}
					ReleaseSRWLockExclusive( &ReqSimulationLock );

					if( hSimulationEvent )
						SetEvent( hSimulationEvent );
				}

				UI_QueuePaint( );
			}
		}
		else if( LOWORD( wParam ) == uihidecomponents.message_id || LOWORD( wParam ) == uihideliquidpurities.message_id || 
			LOWORD( wParam ) == uihidevapourpurity.message_id || LOWORD( wParam ) == uihiderecovery.message_id ) 
		{
			if( HIWORD( wParam ) == BN_CLICKED ) {
				UI_QueuePaint( );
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

	ListConstruct( &Distillation.lines, sizeof( GraphLine* ) );
	ListConstruct( &VLE.lines, sizeof( GraphLine* ) );
	ListConstruct( &pathPointList, sizeof( PointF ) );
	ListConstruct( &pathRenderData, sizeof( LineRenderData ) );
	ListConstruct( &GDIResources, sizeof( GdiplusBase* ) );

	InitGraphBounds( &Distillation.x,		L"Distilled weight%",	0.f, 100.f );
	InitGraphBounds( &Distillation.y,		L"T °C",				0.f, 150.f );
	InitGraphBounds( &Distillation.altY,	L"Weight%",				0.f, 100.f );

	InitGraphBounds( &VLE.x,				L"Liquid/vapour mol%",	0.f, 100.f );
	InitGraphBounds( &VLE.y,				L"T °C",				0.f, 150.f );
	InitGraphBounds( &VLE.altY,				NULL,					0.f, 0.f );		// disabled

	Distillation.rnumMissing = 0;
	VLE.rnumMissing = 0;

	offscreen			= NULL;
	ff_segoe			= NULL;
	segoe_8				= NULL;
	segoe_8_bold		= NULL;
	segoe_dh			= NULL;
	segoe_dh_bold		= NULL;
	numUIElements		= 0;
	blockEditMessage	= TRUE;		// remain blocked until all controls setup
	drawVLE				= FALSE;
	rawSelectedCOI		= -1;		// default to MVC

	// non-critical variables left uninitialised, will be computed once we setup the UI or hit paint
}

BOOL UI_Create( ) {
	pErrorMsg = TEXT( "UI error" );

	LOGFONT logfont;
	hDefaultFont	= (HFONT) GetStockObject(DEFAULT_GUI_FONT);

	InitializeSRWLock( &Distillation.lock );
	InitializeSRWLock( &VLE.lock );

	// the lines have a fixed position in the list so overlaying is always consistent
	ListReserve( &Distillation.lines, LINE_DISTILLATION_COUNT, LIST_PRIORITY_BACK, FALSE );
	Distillation.lines.size = LINE_DISTILLATION_COUNT;

	ListReserve( &VLE.lines, LINE_VLE_COUNT, LIST_PRIORITY_BACK, FALSE );
	VLE.lines.size = LINE_VLE_COUNT;

	// mark empty
	memset( Distillation.lines.memory, 0, Distillation.lines.type * Distillation.lines.size );
	memset( VLE.lines.memory, 0, VLE.lines.type * VLE.lines.size );

	if( !GetObject(hDefaultFont, sizeof(LOGFONT), &logfont) )
		return FALSE;

	defaultFontSize.Width = abs( logfont.lfWidth );
	defaultFontSize.Height = abs( logfont.lfHeight );

	{
		pErrorMsg		= TEXT( "Font error" );

		InitGDIResource( FontFamily, ff_segoe, TEXT( "Segoe UI" ) );
		InitGDIResource( Font, segoe_8, ff_segoe, 10, FontStyleRegular, UnitPixel );
		InitGDIResource( Font, segoe_8_bold, ff_segoe, 10, FontStyleBold, UnitPixel );
		InitGDIResource( Font, segoe_dh, ff_segoe, defaultFontSize.Height, FontStyleRegular, UnitPixel );
		InitGDIResource( Font, segoe_dh_bold, ff_segoe, defaultFontSize.Height, FontStyleBold, UnitPixel );

		pErrorMsg		= TEXT( "Resource error" );

		REAL infoDashes[ ] = { 2, 1 };

		InitGDIResource( Pen, pen_topWindowBar, Color( 255, 0, 0, 255 ) );
		InitGDIResource( Pen, pen_InfoIdealDash, Color( 255, 40, 40, 40 ), 2.f );	pen_InfoIdealDash->SetDashPattern( infoDashes, ARRAYSIZE( infoDashes ) );
		InitGDIResource( Pen, pen_InfoUNIFACLine, Color( 255, 40, 40, 40 ), 2.f );
		InitGDIResource( SolidBrush, brush_UIText, Color( 255, 40, 40, 40 ) );
		InitGDIResource( SolidBrush, brush_componentText, Color( 200, 40, 40, 40 ) );
		InitGDIResource( SolidBrush, brush_COIIsMVCText, Color( 200, 100, 100, 255 ) );
		InitGDIResource( SolidBrush, brush_COIIsSelectedText, Color( 200, 0, 0, 255 ) );
		InitGDIResource( SolidBrush, brush_componentListBg, Color( 80, 255, 200, 180 ) );
		InitGDIResource( Pen, brush_componentListOutline, Color( 128, 40, 40, 40 ) );
		InitGDIResource( SolidBrush, brush_legendText, Color( 255, 55, 96, 179 ) );
		InitGDIResource( SolidBrush, brush_warningText, Color( 255, 255, 0, 0 ) );

		InitGDIResource( Pen, pen_axis, Color( 255, 0, 0, 255 ) );
		InitGDIResource( SolidBrush, brush_axisArrow, Color(255, 0, 0, 255) );
		InitGDIResource( Pen, pen_denomLineBold, Color( 128, 40, 40, 40 ) );
		InitGDIResource( Pen, pen_denomLineNormal, Color( 64, 40, 40, 40 ) );
		InitGDIResource( Pen, pen_denomNotch, Color( 255, 0, 0, 255 ) );
		InitGDIResource( SolidBrush, bruch_notchValue, Color( 255, 40, 40, 40 ) );

		REAL idealLineDashes[ ] = { 5, 6, 5, 5 };		// (multiplied by pen width)
		
		InitGDIResource( Pen, pen_idealT, Color( 255, 31, 119, 180 ), 2.f );				pen_idealT->SetDashPattern( idealLineDashes, ARRAYSIZE( idealLineDashes ) );
		InitGDIResource( Pen, pen_idealxWt, Color( 255, 217, 95, 2 ), 2.f );				pen_idealxWt->SetDashPattern( idealLineDashes, ARRAYSIZE( idealLineDashes ) );
		InitGDIResource( Pen, pen_idealyWt, Color( 255, 107, 174, 214 ), 2.f );				pen_idealyWt->SetDashPattern( idealLineDashes, ARRAYSIZE( idealLineDashes ) );
		InitGDIResource( Pen, pen_idealRecovery, Color( 255, 44, 160, 44 ), 2.f );			pen_idealRecovery->SetDashPattern( idealLineDashes, ARRAYSIZE( idealLineDashes ) );
		InitGDIResource( Pen, pen_idealDistillateWt, Color( 255, 253, 174, 107 ), 2.f );	pen_idealDistillateWt->SetDashPattern( idealLineDashes, ARRAYSIZE( idealLineDashes ) );
		InitGDIResource( Pen, pen_idealVLEx, Color( 255, 217, 95, 90 ), 2.f );				pen_idealVLEx->SetDashPattern( idealLineDashes, ARRAYSIZE( idealLineDashes ) );
		InitGDIResource( Pen, pen_idealVLEy, Color( 255, 70, 140, 214 ), 2.f );				pen_idealVLEy->SetDashPattern( idealLineDashes, ARRAYSIZE( idealLineDashes ) );

		InitGDIResource( Pen, pen_UNIFACT, Color( 255, 31, 119, 180 ), 2.f );
		InitGDIResource( Pen, pen_UNIFACxWt, Color( 255, 217, 95, 2 ), 2.f );
		InitGDIResource( Pen, pen_UNIFACyWt, Color( 255, 107, 174, 214 ), 2.f );
		InitGDIResource( Pen, pen_UNIFACRecovery, Color( 255, 44, 160, 44 ), 2.f );
		InitGDIResource( Pen, pen_UNIFACDistillateWt, Color( 255, 253, 174, 107 ), 2.f );
		InitGDIResource( Pen, pen_UNIFACVLEx, Color( 255, 217, 95, 90 ), 2.f );
		InitGDIResource( Pen, pen_UNIFACVLEy, Color( 255, 70, 140, 214 ), 2.f );

		InitGDIResource( GraphicsPath, path_Lines );

		pErrorMsg		= TEXT( "UI error" );

		pen_lineLookup[ IDEAL_SIM_T ] = pen_idealT;
		pen_lineLookup[ IDEAL_SIM_COI_XWT ] = pen_idealxWt;
		pen_lineLookup[ IDEAL_SIM_COI_YWT ] = pen_idealyWt;
		pen_lineLookup[ IDEAL_SIM_COI_RECOVERY ] = pen_idealRecovery;
		pen_lineLookup[ IDEAL_SIM_COI_DSTLWT ] = pen_idealDistillateWt;
		pen_lineLookup[ IDEAL_VLE_T_X ] = pen_idealVLEx;
		pen_lineLookup[ IDEAL_VLE_T_Y ] = pen_idealVLEy;

		pen_lineLookup[ UNIFAC_SIM_T ] = pen_UNIFACT;
		pen_lineLookup[ UNIFAC_SIM_COI_XWT ] = pen_UNIFACxWt;
		pen_lineLookup[ UNIFAC_SIM_COI_YWT ] = pen_UNIFACyWt;
		pen_lineLookup[ UNIFAC_SIM_COI_RECOVERY ] = pen_UNIFACRecovery;
		pen_lineLookup[ UNIFAC_SIM_COI_DSTLWT ] = pen_UNIFACDistillateWt;
		pen_lineLookup[ UNIFAC_VLE_T_X ] = pen_UNIFACVLEx;
		pen_lineLookup[ UNIFAC_VLE_T_Y ] = pen_UNIFACVLEy;
	}

	{
		if( !CreateUIElement( &uicomponent, UI_DROPDOWN, 10, 24, 200, 400, NULL ) )
			return FALSE;

		UINT i, count;
		count = ListSize( &Indexed );

		for( i=0; i<count; ++i ) {
			IndexedComponent* indexed = ListPtr( IndexedComponent, &Indexed, i );
			SendMessageW( uicomponent.hwnd, CB_ADDSTRING, 0, ( LPARAM ) indexed->name );		// always WCHAR
		}
		SendMessage( uicomponent.hwnd, CB_SETCURSEL, 0, 0 );
	}

	{
		COMBOBOXINFO info;
		info.cbSize = sizeof(info);
		if( !GetComboBoxInfo( uicomponent.hwnd, &info ) )
			return FALSE;

		if( !CreateUIElement( &uiweight, UI_EDIT, uicomponent.x + uicomponent.w + DefLGap, uicomponent.y, 60, 6+abs( info.rcItem.bottom - info.rcItem.top ), TEXT( "0" ) ) )
			return FALSE;		// the +6 doesn't make sense - thanks win32

		if( !CreateUIElement( &uiweightspin, UI_SPIN_ARROWS, 0,0,0,0, NULL ) )
			return FALSE;
		SendMessage( uiweightspin.hwnd, UDM_SETBUDDY, ( WPARAM ) uiweight.hwnd, 0 );
		SendMessage( uiweightspin.hwnd, UDM_SETRANGE, 0, MAKELPARAM( 100, 0 ) );
	}

	{
		if( !CreateUIElement( &uibalance, UI_BUTTON, uiweight.x + uiweight.w + DefLGap, uiweight.y, 60, uiweight.h, TEXT( "Balance" ) ) )
			return FALSE;
	}

	{
		if( !CreateUIElement( &uicoi, UI_BUTTON, uibalance.x + uibalance.w + DefLGap, uibalance.y, uibalance.w, uibalance.h, TEXT( "Analyse" ) ) )
			return FALSE;
	}

	{
		if( !CreateUIElement( &uipressure, UI_EDIT, uicoi.x + uicoi.w + DefLGap * 4, uicoi.y, uiweight.w, uiweight.h, TEXT( "100" ) ) )
			return FALSE;		// inclusivity means +1 needed to height calc?
		uipressure.custom_data = 100;

		if( !CreateUIElement( &uipressurespin, UI_SPIN_ARROWS, 0,0,0,0, NULL ) )
			return FALSE;
		SendMessage( uipressurespin.hwnd, UDM_SETBUDDY, ( WPARAM ) uipressure.hwnd, 0 );
		SendMessage( uipressurespin.hwnd, UDM_SETRANGE, 0, MAKELPARAM( 300, 1 ) );
	}

	{
		if( !CreateUIElement( &uiplates, UI_EDIT, uipressure.x + uipressure.w + DefLGap, uipressure.y, uipressure.w, uipressure.h, TEXT( "0" ) ) )
			return FALSE;		// inclusivity means +1 needed to height calc?
		uiplates.custom_data = 0;

		if( !CreateUIElement( &uiplatespin, UI_SPIN_ARROWS, 0,0,0,0, NULL ) )
			return FALSE;
		SendMessage( uiplatespin.hwnd, UDM_SETBUDDY, ( WPARAM ) uiplates.hwnd, 0 );
		SendMessage( uiplatespin.hwnd, UDM_SETRANGE, 0, MAKELPARAM( 10, 0 ) );
	}

	{
		if( !CreateUIElement( &uitoggleview, UI_BUTTON, uiplates.x + uiplates.w + DefLGap, uiplates.y, uibalance.w, uiplates.h, TEXT( "VLE/sim" ) ) )
			return FALSE;
	}

	{
		if( !CreateUIElement( &uihidecomponents, UI_CHECKBOX, uitoggleview.x + uitoggleview.w + DefLGap * 4, DefSGap*2, 140, uitoggleview.h - 2, TEXT( "Hide modelled?" ) ) )
			return FALSE;
		if( !CreateUIElement( &uihideunifac, UI_CHECKBOX, uihidecomponents.x, uihidecomponents.y + uihidecomponents.h, uihidecomponents.w, uihidecomponents.h, TEXT( "Hide UNIFAC?" ) ) )
			return FALSE;
		if( !CreateUIElement( &uihideideal, UI_CHECKBOX, uihideunifac.x, uihideunifac.y + uihideunifac.h, uihideunifac.w, uihideunifac.h, TEXT( "Hide ideal solution?" ) ) )
			return FALSE;
	}

	{
		if( !CreateUIElement( &uihideliquidpurities, UI_CHECKBOX, uihidecomponents.x + uihidecomponents.w + DefLGap, uihidecomponents.y, uihidecomponents.w, uihidecomponents.h, TEXT( "Hide liquid purities?" ) ) )
			return FALSE;
		if( !CreateUIElement( &uihidevapourpurity, UI_CHECKBOX, uihideliquidpurities.x, uihidecomponents.y + uihidecomponents.h, uihideliquidpurities.w, uihideliquidpurities.h, TEXT( "Hide vapour purity?" ) ) )
			return FALSE;
		if( !CreateUIElement( &uihiderecovery, UI_CHECKBOX, uihidevapourpurity.x, uihidevapourpurity.y + uihidevapourpurity.h, uihidevapourpurity.w, uihidevapourpurity.h, TEXT( "Hide recovery?" )  ) )
			return FALSE;
	}

	SendMessage( uihideliquidpurities.hwnd, BM_SETCHECK, BST_CHECKED, 0 );
	SendMessage( uihidevapourpurity.hwnd, BM_SETCHECK, BST_CHECKED, 0 );
	SendMessage( uihiderecovery.hwnd, BM_SETCHECK, BST_CHECKED, 0 );

	// allow edit to respond to user inputs
	blockEditMessage = FALSE;
	pErrorMsg = NULL;
	return TRUE;
}

VOID UI_Shutdown( ) {

	UINT i, count;

	count = ListSize( &GDIResources );
	for( i=0; i<count; ++i ) {
		GdiplusBase* elem = *ListPtr( GdiplusBase*, &GDIResources, count-i-1 );		// do it in reverse order, just in case later resources depend on earlier ones, etc
		delete elem;
	}

	ListDeallocate( &Distillation.lines );
	ListDeallocate( &VLE.lines );
	ListDeallocate( &pathPointList );
	ListDeallocate( &pathRenderData );
	ListDeallocate( &GDIResources );

	// the only GDI resource that's not automatically deleted
	delete offscreen;
}

VOID UI_QueuePaint( ) {
	InvalidateRect( hParentWnd, NULL, FALSE );
}
