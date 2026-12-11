#include "unifac.h"
#include "ui.h"

#include <gdiplus.h>
using namespace Gdiplus;		// for PointF

#if SUPPRESS_WARNINGS
#pragma warning( disable : 4244 )		// '=': conversion from 'double' to 'FLOAT', possible loss of data
#pragma warning( disable : 4389 )		// '==': signed/unsigned mismatch
#pragma warning( disable : 4018 )		// '<': signed/unsigned mismatch
#pragma warning( disable : 4312 )		// 'type cast': conversion from 'UINT' to 'LinearSubgroupData *' of greater size
#pragma warning( disable : 4701 )		// potentially uninitialized local variable 'multiple' used
#endif

#if USE_ASSERT
//#define UNIFAC_TEST	1		// enforce test case?
#endif

// #define UseBisectionAccel 1	// pending benchmark to see if this actually improves rate of convergence
#define MaxAccuracy	1			// enforce very low tolerances/high iteration counts?

/// globals
InsulatedGlobalSimData gSim;

/// file only
typedef union {
	FLOAT fval;
	INT ival;
} NumberToken;

typedef enum {
	PUNIT_KPA,
	PUNIT_MBAR,
	PUNIT_PA,
	PUNIT_BAR,
	PUNIT_MMHG_TORR,
	PUNIT_PSI,
	PUNIT_ATM,
	PUNIT_PRESSURE_DEFAULT = PUNIT_KPA		// default is what we assume the file is parsed as, may be converted for calculations
} UnitPressure;

typedef enum {
	BASE_E,
	BASE_10,
	BASE_DEFAULT = BASE_E					// as above
} LogBase;

typedef enum {
	TUNIT_K,
	TUNIT_C,
	TUNIT_F,
	TUNIT_R,
	TUNIT_TEMPERATURE_DEFAULT = TUNIT_C		// as above
} UnitTemperature;

typedef enum {
	TokenEOF = EOF,
	TokenOkay,
	TokenFail,				// never found a token
	TokenMalformed			// invalid characters, token started but never stopped, empty token
} TokenResult;

typedef struct {
	SimulatedComponent* coi;		// unchanging
	FLOAT initialCOIWeight;
	FLOAT initialWeight;
	FLOAT initialMols;

	FLOAT MolsSinceRecord;			
	GraphLine* t;					// swapped out between UNIFAC/ideal solution
	GraphLine* xwt;					// 
	GraphLine* ywt;
	GraphLine* recovery;
	GraphLine* dstlwt;
} DataRecorder;

typedef struct {
	SimulatedPart* memSimParts;					// not read directly, see UNIFAC_PartitionMemory
	FLOAT* writeNextMols;						// for VLLE
	MissingInteraction missing[ MAX_MISSING_INTERACTIONS ];
	UINT numMissing;

	//
	// components are converted from file space (file_parts) to linear space (MixLinearParts),
	// and then a compressed list (MixCompressedParts) is built and that's what is used for the simulator (eki, tmk, etc)
	//

	UINT*			LinearToCompressed;		// to go from linear part to index used for eki, tmk, etc
	UINT*			CompressedToLinear;		// 
	ComponentPart*	MixLinearParts;			// sum of v_k for all components in a mixture
	List			MixCompressedParts;		// ComponentPart; as above
	List			bytes;					// BYTE; raw memory that is assigned to eki, tmk, etc + simulated->compressed_parts
} UNIFACShared;

typedef struct {
	// NOTE: temperature dependent tables have two values (numerical derivative)
	FLOAT J_denom, L_denom;
	FLOAT* eki, *thetak, *tmk_0, *tmk_1, *bik_0, *bik_1, *sk_0, *sk_1;		// tables
	FLOAT* phase_x_i;
} UNIFACLiquidPhase;

// file handling
static INT	GetMaxIndexableMainGroup( );
static INT	GetMaxIndexableSubGroup( );
static TokenResult GetNextToken( FILE* file, INT* lineCount, PCHAR buffer, INT bufferSize, NumberToken* num, BOOL readAsInteger, BOOL surroundedByWhitespace, 
	BOOL toLowerCase = FALSE, INT* bufferCharsCopied = NULL, CONST INT* skipChars = NULL, UINT numSkipChars = 0 );
static BOOL ReadSubGroups( );
static BOOL ReadMainGroups( );
static BOOL ReadComponents( );

// solution thermodynamics
static VOID UNIFAC_PartitionMemory( );
static VOID UNIFAC_CompositionDependent( UNIFACLiquidPhase* L );
static VOID UNIFAC_TemperatureDependent( UNIFACLiquidPhase* L, FLOAT T, BOOL useAltTemp );
static FLOAT LiquidPhaseActivityCoeff( UNIFACLiquidPhase* L, UINT i, SimulatedComponent* isim, FLOAT T, BOOL useAltTemp );
static FLOAT PureComponentBP( IndexedComponent* i, FLOAT P, FLOAT lnP );
static FLOAT IdealSolutionBP( FLOAT P, FLOAT lnP );
static FLOAT UNIFACVLLEBP( FLOAT P, FLOAT lnP, BOOL dryOrganics, BOOL pureWater, FLOAT startTKelvinOpt );
static FLOAT UNIFACSinglePhaseBP( UNIFACLiquidPhase* L, FLOAT P, FLOAT lnP, FLOAT startTKelvinOpt );
static VOID NormalizePhaseComposition( UNIFACLiquidPhase* L, FLOAT* liqSumOpt );
static VOID NormalizeVapourComposition( );

#define UNIFAC_OPT_UNINITALIZED ( -1.f )		// for optional parameters into UNIFAC functions, means that it is uninitialised

// shared/for handling visualisation
static VOID AllocGraphEntries( LineID id, GraphLine* tmp, BOOL altYAxis );
static GraphLine* GetGraphLine( LineID id );
static VOID RecordToGraphLine( GraphLine* gl, PointF* point );
static VOID FlushGraphLine( GraphPaper* paper, GraphLine* gl );
static VOID OnAcquireGraphLock( GraphPaper* paper, BOOL* needsClear );

// VLE
static VOID ComputeVLE( SimulatedComponent* coi, UINT coiIndex, FLOAT initialWeight, FLOAT initialMols, FLOAT P, FLOAT lnP, BOOL* needsClearVLE );

// simulation
static VOID RecordData( DataRecorder* dr, FLOAT bpInK, FLOAT mixtureWeight, FLOAT mixtureMols, FLOAT vapourStepWeight );
static VOID RunSimulation( SimulatedComponent* coi, UINT coiIndex, FLOAT initialWeight, FLOAT initialMols, FLOAT P, FLOAT lnP, BOOL* needsClearDistillation );

// setting up before simulation/VLE
static VOID AddToSimulatedList( IndexedComponent* indexed, FLOAT weight );
static DWORD WINAPI SimulationThread( LPVOID lpParam );

VOID UNIFAC_Entry( );
BOOL UNIFAC_Create( );
VOID UNIFAC_Shutdown( );

BOOL UNIFAC_LaunchSimulationThread( );
VOID UNIFAC_CacheComponentBP( IndexedComponent* i, CachedBP* bp, FLOAT P, FLOAT* lnP, BOOL degC );

#define FILE_MAIN_GROUPS	"UNIFAC main.txt"
#define FILE_SUB_GROUPS		"UNIFAC sub.txt"
#define FILE_COMPONENTS		"UNIFAC components.txt"

#define InteractionInvalidValue	( 1u<<31u )			// -0.f
#define IsInteractionPresent( InteractionValue )	( ( InteractionValue.ival ) != ( InteractionInvalidValue ) )

typedef struct {
//	BYTE pad0[ cacheline ];
	TCHAR			ErrorBuffer[256];
	HashMap			SubgroupsLookup;	// SubgroupData*; each value is a ptr to SubgroupData. only used during initialisation
	List			SubgroupsInternal;	// SubgroupData;  big list of all subgroups
	NumberToken*	Maingroups;			// a_ij
	CachedBP*		BPMemory;			// 
	List			SubgroupsName;		// RenderName

	RequestedComputation SimulationComputed;	// for this simulation (ReqSimulation/LocalSimulation counter), what have we already computed...
	List				 Simulated;				// SimulatedComponent
	UNIFACShared		 UNIFAC;
	UNIFACLiquidPhase	 L0, L1;

	List		GraphLines;						// GraphLine; 
	List		DistillationLinesPending;		// GraphLine*; lines waiting to be added/replaced in Distillation graph
	List		VLELinesPending;				// GraphLine*;

	INT			MainGroup_MaxIndexable;
	INT			SubGroup_MaxIndexable;

	// thread local copies of the ui settings
	UINT		LocalSimulation;
	FLOAT		LocalPressure;
	INT			LocalCOI;
	UINT		LocalPlates;
	RequestedComputation	LocalCompute;		// what did the user ask to compute?
	BOOL		LocalVLLE, LocalDryOrganics, LocalPureWater;
} InsulatedLocalSimData;

static InsulatedLocalSimData vars;

static INT GetMaxIndexableMainGroup( ) {
	Assert( ListSize( &vars.SubgroupsInternal ) > 0 );
	SubgroupData* maxSubData;
	maxSubData = ListPtr( SubgroupData, &vars.SubgroupsInternal, ListSize( &vars.SubgroupsInternal )-1 );
	
	return maxSubData->mainGroup;
}

static INT GetMaxIndexableSubGroup( ) {
	Assert( ListSize( &vars.SubgroupsInternal ) > 0 );
	return ListSize( &vars.SubgroupsInternal ) - 1;
}

#define ReadAsInteger	TRUE
#define ReadAsFloat		FALSE
#define ReadAsString	FALSE

#define ByWhitespace	TRUE
#define ByQuotes		FALSE

// find the next value surrounded by quotes like "400" or "example"
// the NumberToken* can be NULL, for string tokens
// also, the token can be surrounded by whitespace/newlines
//
// leading whitespace is skipped but not trailing whitespace - have to use skip chars for that
//
static TokenResult GetNextToken( FILE* file, INT* lineCount, PCHAR buffer, INT bufferSize, NumberToken* num, BOOL readAsInteger, BOOL surroundedByWhitespace, 
	BOOL toLowerCase, INT* bufferStrlen, CONST INT* skipChars, UINT numSkipChars ) 
{
	INT bufferPtr, searchedChars;
	BOOL skipLeadingWhitespace;

	INT ch = 0;
	BOOL currentChIsTokenIdentifier;

	CONST INT noTokenFound			= -1;
	CONST INT startProcessingToken	= 0;
	CONST INT maxSearchChars		= 64;

	bufferPtr				= noTokenFound;
	searchedChars			= 0;
	skipLeadingWhitespace	= TRUE;
	buffer[ 0 ]				= '\0';

	if( bufferStrlen )
		*bufferStrlen = 0;

	while( searchedChars < maxSearchChars ) {
		++searchedChars;

		ch = fgetc( file );

		// keep eating characters until the next line
		if ( ch == '~' ) {
			while( TRUE ) {		// sadly forced to spin 'forever' here, since if we bail early we will start trying to process tokens
				ch = fgetc( file );
				if( ch == EOF || ch == '\0' || ch == '\n' )	
					break;
			}
		}
		if( ch == '\n' ) {
			++( *lineCount );
		}

		// when surrounded by whitespace, new lines, EOF, etc can mark the end of a token
		if( surroundedByWhitespace ) {
			if( bufferPtr == noTokenFound ) {
				currentChIsTokenIdentifier = ( ch == ' ' || ch == '\t' );

				// with no token started, these are all handled the same as the quotes case
				if( ch == EOF || ch == '\0' || ch == '\n' )
					break;
			}
			else {
				currentChIsTokenIdentifier = ( ch == ' ' || ch == '\t' ) && !skipLeadingWhitespace;		// only note the start of the token once

				// with a token found, we treat these like finding white space
				// since otherwise we wouldn't find tokens at the end of a line
				if( ch == EOF || ch == '\0' || ch == '\n' )
					currentChIsTokenIdentifier = TRUE;

				// kind of a weird case with EOF here - we don't flag EOF, next call will have to do that
			}

			// handle when a token has no whitespace on a new line
			if( searchedChars==1 && !currentChIsTokenIdentifier )
				bufferPtr = startProcessingToken;
		}
		// with quotes, it's simpler and more strict
		else {
			if( ch == EOF || ch == '\0' || ch == '\n' )
				break;

			currentChIsTokenIdentifier = ( ch == '\"' );
		}

		if( currentChIsTokenIdentifier ) {
			
			// first case, initial quote/whitespace signals the start of the token
			if( bufferPtr == noTokenFound ) {
				bufferPtr = startProcessingToken;
				continue;
			}
			// otherwise, this signals the end of the token

			// we never found anything, so stop here
			if( skipLeadingWhitespace )
				break;

			Assert( bufferPtr > 0 );
			buffer[ bufferPtr ] = '\0';

			if( bufferStrlen )
				*bufferStrlen = bufferPtr;

			if( bufferPtr > 0 ) {
				// some data to process
				if( num ) {
					if( readAsInteger ) num->ival = atoi( buffer ); 
					else num->fval = atof( buffer );
				}
			}
			else {
				// empty, assume default value of zero
				if( num ) {
					if( readAsInteger ) num->ival = 0; 
					else num->fval = 0;
				}
			}

			return TokenOkay;
		}
		
		if( bufferPtr == noTokenFound )
			continue;

		// we have started the token, but there may be some leading whitespace to skip
		if( skipLeadingWhitespace ) {
			if( ch == ' ' || ch == '\t' )
				continue;		// don't advance buffer ptr
			skipLeadingWhitespace = FALSE;
		}

		//
		// when reading as a number, make sure there are no bad characters
		if( num ) {
			if( ch == '.' || ch == 'e' || ch == 'E' || ch == '+' ) {
				if( readAsInteger )
					break;
			}
			else if( ( ch < '0' || ch > '9' ) && ( ch != '-' ) )
				break;
		}

		if( bufferPtr >= bufferSize )
			break;

		if( skipChars ) {
			UINT j;
			for( j=0; j<numSkipChars; ++j ) {
				if( ch == skipChars[ j ] )
					break;
			}

			// part of the blacklist, ignore it
			if( j<numSkipChars )
				continue;
		}
		if( toLowerCase ) {
			if( ch >= 'A' && ch <= 'Z' ) 
				ch += 'a' - 'A';
		}

		// normal char, add to list
		buffer[ bufferPtr++ ] = ch;
	}

	// exceeded search space, probably a fatal error
	buffer[ 0 ] = '\0';

	if( num ) {
		if( readAsInteger ) num->ival = 0; 
		else num->fval = 0;
	}

	if( ch == EOF )
		return TokenEOF;

	// for surrounded by whitespace, this indicates some trailing whitespace on the end of a line
	// for surrounded by quotes, this is an empty or unclosed token
	if( bufferPtr != noTokenFound && !surroundedByWhitespace )
		return TokenMalformed;

	return TokenFail;
}

static BOOL ReadSubGroups( ) {
	FILE* file;
	INT lineCount, index;
	BOOL resultOkay, inMainGroup;

	// tokens
	CHAR buffer[ 64 ];
	NumberToken num1, num2;
	TokenResult result;

	// data storage
	UINT hash;
	BOOL hashMapOkay;
	SubgroupData subgroup;
	RenderName name;

	if( fopen_s( &file, FILE_SUB_GROUPS, "r" ) )
		return FALSE;
	lineCount	= 0;
	index		= 0;
	resultOkay	= FALSE;
	inMainGroup	= FALSE;

	HashMapReserve( &vars.SubgroupsLookup, NULL, 64, TRUE );

	while( TRUE ) {
		
		result = GetNextToken( file, &lineCount, buffer, ARRAYSIZE( buffer ), NULL, ReadAsString, ByWhitespace );
		if( result == TokenEOF ) {
			resultOkay = ( ListSize( &vars.SubgroupsInternal ) > 0 );
			break;
		}
		if( result != TokenOkay )
			continue;

		// end of main group, advance index
		if( !strcmp( buffer, "}" ) ) {
			if( !inMainGroup ) {
				_stprintf_s( vars.ErrorBuffer, ARRAYSIZE( vars.ErrorBuffer ), TEXT( FILE_SUB_GROUPS " error near line %d. Missing opening {" ), lineCount );
				gMain.pErrorMsg = vars.ErrorBuffer;
				break;
			}
			inMainGroup = FALSE;
			index = index + 1;
			continue;
		}

		// start of new main group, but not much to do except error check
		if( !strcmp( buffer, "{" ) ) {
			if( inMainGroup ) {
				_stprintf_s( vars.ErrorBuffer, ARRAYSIZE( vars.ErrorBuffer ), TEXT( FILE_SUB_GROUPS " error near line %d. Missing closing }" ), lineCount );
				gMain.pErrorMsg = vars.ErrorBuffer;
				break;
			}
			inMainGroup = TRUE;
			continue;
		}

		// trying to set index, be careful
		if( !strcmp( buffer, "i" ) ) {

			result = GetNextToken( file, &lineCount, buffer, ARRAYSIZE( buffer ), &num1, ReadAsInteger, ByQuotes );
			if( ( result != TokenOkay ) || ( num1.ival < index ) || ( num1.ival >= 128 ) ) {
				_stprintf_s( vars.ErrorBuffer, ARRAYSIZE( vars.ErrorBuffer ), TEXT( FILE_SUB_GROUPS " error near line %d when attempting to read index" ), lineCount );
				gMain.pErrorMsg = vars.ErrorBuffer;
				break;
			}

			index = num1.ival;
			continue;
		}

		// down here, it's a sub group label like CH3
		hash = GetHash( buffer );		// get hash before buffer gets overwritten

		// save off the name, so we can notify about missing group interactions
		INT len = MultiByteToWideChar( CP_UTF8, 0, buffer, -1, NULL, 0 );

		name.allocSize	= sizeof( WCHAR ) * len;
		name.str		= ( WCHAR* ) memalloc( name.allocSize );

		MultiByteToWideChar( CP_UTF8, 0, buffer, -1, name.str, len );
		ListPushBack( &vars.SubgroupsName, 16, LIST_PRIORITY_BACK, &name );

		// fetch relative volume and surface area contributions, but only if we're in a main group
		if( !inMainGroup || 
			( GetNextToken( file, &lineCount, buffer, ARRAYSIZE( buffer ), &num1, ReadAsFloat, ByQuotes ) != TokenOkay ) ||
			( GetNextToken( file, &lineCount, buffer, ARRAYSIZE( buffer ), &num2, ReadAsFloat, ByQuotes ) != TokenOkay ) )
		{
			_stprintf_s( vars.ErrorBuffer, ARRAYSIZE( vars.ErrorBuffer ), TEXT( FILE_SUB_GROUPS " error near line %d when attempting to read group contributions" ), lineCount );
			gMain.pErrorMsg = vars.ErrorBuffer;
			break;
		}

		hashMapOkay = HashMapAdd( &vars.SubgroupsLookup, hash, ListSize( &vars.SubgroupsInternal ), HashMap_CollisionIsFail );

		if( !hashMapOkay ) {
			_stprintf_s( vars.ErrorBuffer, ARRAYSIZE( vars.ErrorBuffer ), TEXT( FILE_SUB_GROUPS " error near line %d. Hash collision" ), lineCount );
			gMain.pErrorMsg = vars.ErrorBuffer;
			break;
		}

		subgroup.mainGroup = index;
		subgroup.R_k = num1.fval;
		subgroup.Q_k = num2.fval;

		ListPushBack( &vars.SubgroupsInternal, 16, LIST_PRIORITY_BACK, &subgroup );
	}

	if( resultOkay ) {
		// now that the pointers won't change, remap hash entries to point to the subgroup data
		UINT i, numbuckets;
		HashEntry* block, *entry;

		numbuckets = vars.SubgroupsLookup.numbuckets;
		block = vars.SubgroupsLookup.block;

		ShrinkToFit( &vars.SubgroupsInternal, LIST_PRIORITY_BACK );

		for( i=0; i<numbuckets; ++i ) {
			entry = block + i;

			while( TRUE ) {
				if( entry->hash != HASH_INVALID ) {
					entry->value = ( INT_PTR ) ListPtrRaw( &vars.SubgroupsInternal, entry->value );
				}

				entry = entry->next;
				if( !entry )
					break;
			}
		}

		ComponentPart* mixturePart;
		INT scount;
		scount = GetMaxIndexableSubGroup( );

		UINT allocLinearToCompressed	= sizeof( UINT ) * ( scount+1 );
		UINT allocMixLinearParts		= sizeof( ComponentPart ) * ( scount+1 );

		BYTE* memory = ( BYTE* ) memalloc( allocLinearToCompressed + allocMixLinearParts + allocLinearToCompressed );

		vars.UNIFAC.LinearToCompressed = ( UINT* ) ( memory + 0 );
		vars.UNIFAC.MixLinearParts = ( ComponentPart* ) ( memory + allocLinearToCompressed );		//may aswell merge the alloc
		vars.UNIFAC.CompressedToLinear = ( UINT* ) ( memory + allocLinearToCompressed + allocMixLinearParts );

		for( i=0; i<scount+1; ++i ) {
			mixturePart = vars.UNIFAC.MixLinearParts + i;
			mixturePart->data = *ListPtr( SubgroupData, &vars.SubgroupsInternal, i );			// make a copy
			mixturePart->v_k  = 0;
		}
	}

	fclose( file );
	return resultOkay;
}

static BOOL ReadMainGroups( ) {
	FILE* file;
	INT lineCount;
	BOOL resultOkay;

	// tokens
	CHAR buffer[ 64 ];
	NumberToken num1, num2, num3;
	TokenResult result;

	if( fopen_s( &file, FILE_MAIN_GROUPS, "r" ) )
		return FALSE;
	lineCount	= 0;
	resultOkay	= FALSE;

	// get biggest main group index and allocate a square
	INT maxMainGroup	= GetMaxIndexableMainGroup( );
	INT maxSubGroup		= GetMaxIndexableSubGroup( );
	UINT numFloats		= ( maxMainGroup+1 ) * ( maxMainGroup+1 );

	// set the globals
	vars.MainGroup_MaxIndexable = maxMainGroup;
	vars.SubGroup_MaxIndexable  = maxSubGroup;
	
	vars.Maingroups = ( NumberToken* ) memalloc( numFloats * sizeof( NumberToken ) );
	for( UINT i = 0; i < numFloats; ++i ) {
		// assume ideal interaction when interaction is not present, but make sure it's flagged by -0.f
		vars.Maingroups[ i ].ival = InteractionInvalidValue;
	}	

	UINT numInteractions = 0;

	while( TRUE ) {

		result = GetNextToken( file, &lineCount, buffer, ARRAYSIZE( buffer ), &num1, ReadAsInteger, ByQuotes );
		if( result == TokenEOF ) {
			resultOkay = ( numInteractions > 0 );
			break;
		}
		if( result != TokenOkay )
			continue;

		// above, we are starting the read of the triplet
		// down here, we expect that we are in a triplet, 
		// so if this fails it's a corrupt file but above it's okay (comment, whitespace, etc)
		if( ( GetNextToken( file, &lineCount, buffer, ARRAYSIZE( buffer ), &num2, ReadAsInteger, ByQuotes ) != TokenOkay ) ||
			( GetNextToken( file, &lineCount, buffer, ARRAYSIZE( buffer ), &num3, ReadAsFloat, ByQuotes ) != TokenOkay ) )
		{
			_stprintf_s( vars.ErrorBuffer, ARRAYSIZE( vars.ErrorBuffer ), TEXT( FILE_MAIN_GROUPS " error near line %d. Lost track" ), lineCount );
			gMain.pErrorMsg = vars.ErrorBuffer;
			break;
		}

		if( num1.ival < 0 || num2.ival < 0 || num1.ival > maxMainGroup || num2.ival > maxMainGroup ) {
			_stprintf_s( vars.ErrorBuffer, ARRAYSIZE( vars.ErrorBuffer ), TEXT( FILE_MAIN_GROUPS " error near line %d. Out of range interaction" ), lineCount );
			gMain.pErrorMsg = vars.ErrorBuffer;
			break;
		}

		// don't let a typed -0.0 make this think a value is missing
		if( !IsInteractionPresent( num3 ) ) {
			num3.fval = 0.f;
		}

		vars.Maingroups[ num1.ival * ( maxMainGroup+1 ) + num2.ival ].fval = num3.fval;
		++numInteractions;
	}

	fclose( file );
	return resultOkay;
}

static BOOL ReadComponents( ) {
	FILE* file;
	INT lineCount;
	BOOL resultOkay, inComponent;
	IndexedComponent component;
	FilePart part;

	// tokens
	CHAR buffer[ 64 ];
	NumberToken num;
	TokenResult result;
	UINT hash;

	if( fopen_s( &file, FILE_COMPONENTS, "r" ) )
		return FALSE;
	lineCount	= 0;
	resultOkay	= FALSE;
	inComponent = FALSE;

	CONST UINT CloseBrace = GetHash( "}" );
	CONST UINT OpenBrace = GetHash( "{" );

	// required properties
	CONST UINT name = GetHash( "name" );
	CONST UINT MW = GetHash( "MW" );
	CONST UINT A = GetHash( "A" );
	CONST UINT B = GetHash( "B" );
	CONST UINT C = GetHash( "C" );
	// ... and all the UNIFAC subgroups we just computed in ReadSubgroups

	// down here, optional properties
	// unit conversions, which are converted to lower case
	CONST UINT vap			= GetHash( "vap" );
	CONST UINT vap_units	= GetHash( "units" );
	CONST UINT vap_log10	= GetHash( "log10" );
	CONST UINT vap_ln		= GetHash( "ln" );
	CONST UINT vap_K		= GetHash( "k" );
	CONST UINT vap_C		= GetHash( "c" );
	CONST UINT vap_F		= GetHash( "f" );
	CONST UINT vap_R		= GetHash( "r" );

	CONST UINT vap_mbar		= GetHash( "mbar" );
	CONST UINT vap_kpa		= GetHash( "kpa" );
	CONST UINT vap_pa		= GetHash( "pa" );
	CONST UINT vap_bar		= GetHash( "bar" );
	CONST UINT vap_mmhg		= GetHash( "mmhg" );
	CONST UINT vap_torr		= GetHash( "torr" );
	CONST UINT vap_psi		= GetHash( "psi" );
	CONST UINT vap_atm		= GetHash( "atm" );

	// and antoine extensions, also converted to lowercase and with () removed so ln (T) resolves okay
	CONST UINT ext			= GetHash( "ext" );
	CONST UINT ext_t		= GetHash( "t" );
	CONST UINT ext_tpow		= GetHash( "t^" );
	CONST UINT ext_ln_t		= GetHash( "lnt" );
	CONST UINT ext_log10_t	= GetHash( "log10t" );

	CONST INT extSkipChars[ ] = {
		' ', '\t', '(', ')', '[', ']'
	};
	CONST BOOL ConvertToLowerCase = TRUE;

	// (not touched here)
	component.uit_bp = component.simt_bp = NULL;
	component.input_weight = 0;

	component.r = component.q = 0.f;
	component.hasExt = FALSE;
	component.name.str = NULL;
	component.name.allocSize = 0;
	ListConstruct( &component.file_parts, sizeof( FilePart ) );

	part.data = NULL;
	part.v_k  = 0;

	// best to clear these so errors are obvious, since we don't check here
	component.MW = component.A = component.B = component.C = FLT_EPSILON;
	component.D_x_lnT = component.E_x_TF = component.F = component.G_x_TH = component.H = 0.f;		// optional

	UnitPressure unit_pressure			= PUNIT_PRESSURE_DEFAULT;
	UnitTemperature unit_temperature	= TUNIT_TEMPERATURE_DEFAULT;
	LogBase log_base					= BASE_DEFAULT;
	LogBase ext_log_base				= BASE_DEFAULT;

	CONST FLOAT lnOf10 = ln( 10.f );
	CONST FLOAT lnOf100 = ln( 100.f );
	CONST FLOAT lnOf1000 = ln( 1000.f );
	CONST FLOAT lnOf7dot5 = ln( 7.5006157584566f );
	CONST FLOAT lnOf6dot9 = ln( 6.89476f );
	CONST FLOAT lnOf101dot3 = ln( 101.325f );

	while( TRUE ) {

		//
		// each handler is expected to consume the whole line (not including any trailing whitespace or new lines)
		// otherwise, this will rightfully lose track
		//

		result = GetNextToken( file, &lineCount, buffer, ARRAYSIZE( buffer ), NULL, ReadAsString, ByWhitespace );
		if( result == TokenEOF ) {
			resultOkay = ( ListSize( &gSim.Indexed ) > 0 );
			break;
		}
		if( result != TokenOkay )
			continue;

		hash = GetHash( buffer );

		// make sure file is okay
		if( hash == CloseBrace ) {
			if( !inComponent ) {
				_stprintf_s( vars.ErrorBuffer, ARRAYSIZE( vars.ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d. Missing opening {" ), lineCount );
				gMain.pErrorMsg = vars.ErrorBuffer;
				break;
			}
			inComponent = FALSE;

			// end of component, check it's okay and add to list
			if( ( ListSize( &component.file_parts ) <= 0 ) || ( component.name.str == NULL ) ) {
				_stprintf_s( vars.ErrorBuffer, ARRAYSIZE( vars.ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d. Missing key component properties" ), lineCount );
				gMain.pErrorMsg = vars.ErrorBuffer;
				break;
			}

			if( component.D_x_lnT != 0.f || component.E_x_TF != 0.f || component.G_x_TH != 0.f ) {
				component.hasExt = TRUE;

				if( unit_temperature != TUNIT_K ) {
					_stprintf_s( vars.ErrorBuffer, ARRAYSIZE( vars.ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d. Extensions require units of K" ), lineCount );
					gMain.pErrorMsg = vars.ErrorBuffer;
					break;
				}
			}

			// component okay, do unit conversions
			// convert to base e
			switch( log_base ) {
			case BASE_10:
				component.A			*= lnOf10;
				component.B			*= lnOf10;
				component.D_x_lnT	*= lnOf10;
				component.E_x_TF	*= lnOf10;
				component.G_x_TH	*= lnOf10;
				break;

			default:
				break;
			};

			// convert to K
			switch( unit_temperature ) {
			case TUNIT_C:		
				component.C -= 273.15f;
				break;

			case TUNIT_F:
				component.C -= 459.67f;
				// fall through

			case TUNIT_R:		
				component.B *= ( 5.f / 9.f );
				component.C *= ( 5.f / 9.f );
				break;

			default:
				break;
			};

			// convert to kPa
			switch( unit_pressure ) {
			case PUNIT_MBAR:		component.A -= lnOf10;		break;		// would be better as lookup table
			case PUNIT_PA:			component.A -= lnOf1000;	break;
			case PUNIT_BAR:			component.A += lnOf100;		break;
			case PUNIT_MMHG_TORR:	component.A -= lnOf7dot5;	break;
			case PUNIT_PSI:			component.A += lnOf6dot9;	break;
			case PUNIT_ATM:			component.A += lnOf101dot3;	break;
			default:
				break;
			};

			// convert to base e
			if( component.D_x_lnT != 0.f ) {
				switch( ext_log_base ) {
				case BASE_10:
					component.D_x_lnT /= lnOf10;
					break;
				
				default:
					break;
				};
			}

			ShrinkToFit( &component.file_parts, LIST_PRIORITY_BACK );

			ListPushBack( &gSim.Indexed, 16, LIST_PRIORITY_BACK, &component );
			ListConstruct( &component.file_parts, sizeof( FilePart ) );		// hand off memory
			component.name.str = NULL;
			component.name.allocSize = 0;
			component.hasExt = FALSE;
			component.r = component.q = 0.f;

			// best to clear these so errors are obvious, since we don't check here
			component.MW = component.A = component.B = component.C = FLT_EPSILON;

			// reset optional stuff
			component.D_x_lnT = component.E_x_TF = component.F = component.G_x_TH = component.H = 0.f;
			unit_pressure	  = PUNIT_PRESSURE_DEFAULT;
			unit_temperature  = TUNIT_TEMPERATURE_DEFAULT;
			log_base		  = BASE_DEFAULT;
			ext_log_base	  = BASE_DEFAULT;
			continue;
		}
		if( hash == OpenBrace ) {
			if( inComponent ) {
				_stprintf_s( vars.ErrorBuffer, ARRAYSIZE( vars.ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d. Missing closing }" ), lineCount );
				gMain.pErrorMsg = vars.ErrorBuffer;
				break;
			}
			inComponent = TRUE;
			continue;
		}

		// down here, we're trying to process component fields
		//
		if( !inComponent ) {
			_stprintf_s( vars.ErrorBuffer, ARRAYSIZE( vars.ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d. Unexpected token outside of component braces {}" ), lineCount );
			gMain.pErrorMsg = vars.ErrorBuffer;
			break;
		}

		if( hash == name ) {
			if( component.name.str || ( GetNextToken( file, &lineCount, buffer, ARRAYSIZE( buffer ), NULL, ReadAsString, ByQuotes ) != TokenOkay ) ) {
				_stprintf_s( vars.ErrorBuffer, ARRAYSIZE( vars.ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d when trying to read property by 'name'" ), lineCount );
				gMain.pErrorMsg = vars.ErrorBuffer;
				break;
			}

			// GDI uses WCHAR, so have to convert
			INT len = MultiByteToWideChar( CP_UTF8, 0, buffer, -1, NULL, 0 );

			component.name.allocSize = sizeof( WCHAR ) * len;
			component.name.str		 = ( WCHAR* ) memalloc( component.name.allocSize );

			MultiByteToWideChar( CP_UTF8, 0, buffer, -1, component.name.str, len );
			continue;
		}

		// simple float properties, no duplicate checking
		if( hash == MW || hash == A || hash == B || hash == C ) {
			if( GetNextToken( file, &lineCount, buffer, ARRAYSIZE( buffer ), &num, ReadAsFloat, ByQuotes ) != TokenOkay ) {
				_stprintf_s( vars.ErrorBuffer, ARRAYSIZE( vars.ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d when trying to read property by 'MW'" ), lineCount );
				gMain.pErrorMsg = vars.ErrorBuffer;
				break;
			}

			if( hash == MW )
				 component.MW = num.fval;
			else if( hash == A )
				 component.A = num.fval;
			else if( hash == B )
				 component.B = num.fval;
			else component.C = num.fval;

			continue;
		}

		if( hash == vap || hash == vap_units ) {
			UINT j;
			INT oldLineCount = lineCount;
			BOOL errorcase	 = TRUE;

			// vap = "ln", "kPa", "C"
			// therefore, keep processing string tokens till the line/file runs out
			for( j=0; j<4; ++j ) {
				result = GetNextToken( file, &lineCount, buffer, ARRAYSIZE( buffer ), NULL, ReadAsString, ByQuotes, 
					ConvertToLowerCase );

				if( result != TokenOkay ) {
					if( ( result == TokenMalformed ) || ( j == 0 ) )
						break;
					// we must consume the whole line here
					if( ( lineCount <= oldLineCount ) && ( result != TokenEOF ) )
						break;

					errorcase = FALSE;
					break;
				}

				// (just down here to clear the line)
				if( j>=3 )
					break;

				hash = GetHash( buffer );

				if( hash == vap_kpa)		unit_pressure = PUNIT_KPA;			// pressure
				else if( hash == vap_mbar )	unit_pressure = PUNIT_MBAR;
				else if( hash == vap_pa )	unit_pressure = PUNIT_PA;
				else if( hash == vap_bar )	unit_pressure = PUNIT_BAR;
				else if( hash == vap_mmhg )	unit_pressure = PUNIT_MMHG_TORR;
				else if( hash == vap_torr )	unit_pressure = PUNIT_MMHG_TORR;
				else if( hash == vap_psi )	unit_pressure = PUNIT_PSI;
				else if( hash == vap_atm )	unit_pressure = PUNIT_ATM;
				else if( hash == vap_log10 )	log_base		= BASE_10;		// log
				else if( hash == vap_ln )		log_base		= BASE_E;
				else if( hash == vap_K ) unit_temperature		= TUNIT_K;		// temperature
				else if( hash == vap_C ) unit_temperature		= TUNIT_C;
				else if( hash == vap_F ) unit_temperature		= TUNIT_F;
				else if( hash == vap_R ) unit_temperature		= TUNIT_R;
				else break;		// error
			}

			if( errorcase ) {
				_stprintf_s( vars.ErrorBuffer, ARRAYSIZE( vars.ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d when trying to read property by 'vap'" ), lineCount );
				gMain.pErrorMsg = vars.ErrorBuffer;
				break;
			}

			// will do the conversion later when the component is added to the list
			continue;
		}

		if( hash == ext ) {
			
			// extensions are either
			// ext = "212.89", "ln T"
			// ext = "54.2", "T^", "2.3"
			// ext = "54.2", "T"

			if( ( GetNextToken( file, &lineCount, buffer, ARRAYSIZE( buffer ), &num, ReadAsFloat, ByQuotes ) != TokenOkay ) || 
				( GetNextToken( file, &lineCount, buffer, ARRAYSIZE( buffer ), NULL, ReadAsString, ByQuotes,
					ConvertToLowerCase, NULL, extSkipChars, ARRAYSIZE( extSkipChars ) ) != TokenOkay ) ) 
			{
				_stprintf_s( vars.ErrorBuffer, ARRAYSIZE( vars.ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d when trying to read property by 'ext'" ), lineCount );
				gMain.pErrorMsg = vars.ErrorBuffer;
				break;
			}

			hash = GetHash( buffer );

			// logarithmic extension term
			if( hash == ext_ln_t || hash == ext_log10_t ) {

				if( component.D_x_lnT != 0.f ) {
					_stprintf_s( vars.ErrorBuffer, ARRAYSIZE( vars.ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d. Too many extensions" ), lineCount );
					gMain.pErrorMsg = vars.ErrorBuffer;
					break;
				}

				component.D_x_lnT = num.fval;
				ext_log_base = ( hash == ext_log10_t ) ? BASE_10 : BASE_E;
				continue;
			}

			FLOAT multiple, exponent;
			BOOL errorcase = TRUE;

			if( hash == ext_tpow ) {
				multiple = num.fval;

				if( GetNextToken( file, &lineCount, buffer, ARRAYSIZE( buffer ), &num, ReadAsFloat, ByQuotes ) == TokenOkay ) {
					exponent = num.fval;
					errorcase = FALSE;
				}
			}
			else if( hash == ext_t ) {
				multiple = num.fval;
				exponent = 1.f;
				errorcase = FALSE;
			}

			// algebraic extension terms (up to 2)
			if( !errorcase ) {
				if( component.E_x_TF == 0.f ) {
					component.E_x_TF	= multiple;
					component.F			= exponent;
				}
				else if( component.G_x_TH == 0.f ) {
					component.G_x_TH	= multiple;
					component.H			= exponent;
				}
				else {
					_stprintf_s( vars.ErrorBuffer, ARRAYSIZE( vars.ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d. Too many extensions" ), lineCount );
					gMain.pErrorMsg = vars.ErrorBuffer;
					break;
				}

				continue;
			}

			_stprintf_s( vars.ErrorBuffer, ARRAYSIZE( vars.ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d when trying to read property by 'ext'" ), lineCount );
			gMain.pErrorMsg = vars.ErrorBuffer;
			break;
		}

		// has to be a subgroup part
		{
			HashEntry* entry  = HashMapFind( &vars.SubgroupsLookup, hash );
			if( entry && ( GetNextToken( file, &lineCount, buffer, ARRAYSIZE( buffer ), &num, ReadAsInteger, ByQuotes ) == TokenOkay ) ) {
				
				part.data = ( SubgroupData* ) entry->value;
				part.v_k  = num.ival;

				if( ( part.v_k > 0 ) && ( part.v_k < 30 ) ) {
					component.r += part.v_k * part.data->R_k;
					component.q += part.v_k * part.data->Q_k;

					ListPushBack( &component.file_parts, 4, LIST_PRIORITY_BACK, &part );
					continue;
				}
				// else fall through, it's an error
			}
		}

		// (could also be some unprocessed remnants, so best to give a generic error message)
		_stprintf_s( vars.ErrorBuffer, ARRAYSIZE( vars.ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d" ), lineCount );
		gMain.pErrorMsg = vars.ErrorBuffer;
		break;
	}

	// read okay, allocate memory for cached b.p.
	if( resultOkay ) {
		UINT i, count, allocSize;
		IndexedComponent* indexed;
		count = ListSize( &gSim.Indexed );

		allocSize	= sizeof( CachedBP )*count*2 + 64;
		vars.BPMemory	= ( CachedBP* ) memalloc( allocSize );
		memset( vars.BPMemory, 0, allocSize );

		CachedBP* uit = vars.BPMemory;
		CachedBP* simt = ( CachedBP* )( ((UINT_PTR) uit) + sizeof( CachedBP )*count + 64 );		// start at the end of the ui memory + cache line

		for( i=0; i<count; ++i ) {
			indexed = ListPtr( IndexedComponent, &gSim.Indexed, i );
			indexed->uit_bp		= uit + i;
			indexed->simt_bp	= simt + i;
		}
	}

	// we should not have any lingering parts with result okay
	Assert( !resultOkay || ( component.file_parts.memory == NULL ) );
	Assert( !resultOkay || ( component.name.str == NULL ) );

	ListDeallocate( &component.file_parts );
	memfree( component.name.allocSize, component.name.str );
	
	// deallocate SubgroupsLookup now we're done with it
	HashMapDeallocate( &vars.SubgroupsLookup );
	ShrinkToFit( &gSim.Indexed, LIST_PRIORITY_BACK );

	fclose( file );
	return resultOkay;
}

static VOID UNIFAC_PartitionMemory( ) {

	UINT i, simcount, subgroups;
	SimulatedComponent* simulated;
	IndexedComponent* indexed;

	ListClearMaintainAlloc( &vars.UNIFAC.MixCompressedParts, LIST_PRIORITY_BACK );

	// build the compressed parts
	for( i=0; i<vars.SubGroup_MaxIndexable+1; ++i ) {
		ComponentPart* mixture = vars.UNIFAC.MixLinearParts + i;
		if( mixture->v_k > 0 ) {
			vars.UNIFAC.LinearToCompressed[ i ] = ListSize( &vars.UNIFAC.MixCompressedParts );
			vars.UNIFAC.CompressedToLinear[ ListSize( &vars.UNIFAC.MixCompressedParts ) ] = i;
			ListPushBack( &vars.UNIFAC.MixCompressedParts, 8, LIST_PRIORITY_BACK, mixture );
		}
	}

	simcount = ListSize( &vars.Simulated );
	subgroups = ListSize( &vars.UNIFAC.MixCompressedParts );

	// partition memory
	{
		ListClearMaintainAlloc( &vars.UNIFAC.bytes, LIST_PRIORITY_BACK );

		UINT phase_x_i = sizeof( FLOAT ) * simcount;
		UINT eki = sizeof( FLOAT) * ( simcount * subgroups );
		UINT thetak = sizeof( FLOAT ) * ( subgroups );
		UINT tmk = sizeof( FLOAT) * ( subgroups * subgroups );
		UINT bik = sizeof( FLOAT) * ( subgroups * simcount );
		UINT sk	 = sizeof( FLOAT ) * ( subgroups );

		UINT simPartsMem = sizeof( SimulatedPart ) * ( simcount * subgroups );
		UINT writeNextMem = sizeof( FLOAT ) * ( simcount );

		CONST UINT numLiquidPhases = 2;
		UINT sum = numLiquidPhases * (phase_x_i + eki + thetak + tmk*2 + bik*2 + sk*2) + simPartsMem + writeNextMem;		// *2 for temperature dependant

		ListReserve( &vars.UNIFAC.bytes, sum, LIST_PRIORITY_BACK, FALSE );
		vars.UNIFAC.bytes.size = sum;

		UINT ptr = 0;

		// with no VLLE, we will just use L0
		// so for better placement of L0 and memSimParts, assign L1 first
		vars.L1.phase_x_i = ( FLOAT* )( ListPtr( BYTE, &vars.UNIFAC.bytes, ptr ) );	ptr += phase_x_i;
		vars.L1.eki = ( FLOAT* )( ListPtr( BYTE, &vars.UNIFAC.bytes, ptr ) );	ptr += eki;
		vars.L1.thetak = ( FLOAT* )( ListPtr( BYTE, &vars.UNIFAC.bytes, ptr ) ); ptr += thetak;
		vars.L1.tmk_0 = ( FLOAT* )( ListPtr( BYTE, &vars.UNIFAC.bytes, ptr ) ); ptr += tmk;
		vars.L1.tmk_1 = ( FLOAT* )( ListPtr( BYTE, &vars.UNIFAC.bytes, ptr ) ); ptr += tmk;
		vars.L1.bik_0 = ( FLOAT* )( ListPtr( BYTE, &vars.UNIFAC.bytes, ptr ) ); ptr += bik;
		vars.L1.bik_1 = ( FLOAT* )( ListPtr( BYTE, &vars.UNIFAC.bytes, ptr ) ); ptr += bik;
		vars.L1.sk_0 = ( FLOAT* )( ListPtr( BYTE, &vars.UNIFAC.bytes, ptr ) ); ptr += sk;
		vars.L1.sk_1 = ( FLOAT* )( ListPtr( BYTE, &vars.UNIFAC.bytes, ptr ) ); ptr += sk;

		vars.L0.phase_x_i = ( FLOAT* )( ListPtr( BYTE, &vars.UNIFAC.bytes, ptr ) );	ptr += phase_x_i;
		vars.L0.eki = ( FLOAT* )( ListPtr( BYTE, &vars.UNIFAC.bytes, ptr ) );	ptr += eki;
		vars.L0.thetak = ( FLOAT* )( ListPtr( BYTE, &vars.UNIFAC.bytes, ptr ) ); ptr += thetak;
		vars.L0.tmk_0 = ( FLOAT* )( ListPtr( BYTE, &vars.UNIFAC.bytes, ptr ) ); ptr += tmk;
		vars.L0.tmk_1 = ( FLOAT* )( ListPtr( BYTE, &vars.UNIFAC.bytes, ptr ) ); ptr += tmk;
		vars.L0.bik_0 = ( FLOAT* )( ListPtr( BYTE, &vars.UNIFAC.bytes, ptr ) ); ptr += bik;
		vars.L0.bik_1 = ( FLOAT* )( ListPtr( BYTE, &vars.UNIFAC.bytes, ptr ) ); ptr += bik;
		vars.L0.sk_0 = ( FLOAT* )( ListPtr( BYTE, &vars.UNIFAC.bytes, ptr ) ); ptr += sk;
		vars.L0.sk_1 = ( FLOAT* )( ListPtr( BYTE, &vars.UNIFAC.bytes, ptr ) ); ptr += sk;

		vars.UNIFAC.memSimParts = ( SimulatedPart* )( ListPtr( BYTE, &vars.UNIFAC.bytes, ptr ) );	ptr += simPartsMem;
		vars.UNIFAC.writeNextMols = ( FLOAT* )( ListPtr( BYTE, &vars.UNIFAC.bytes, ptr ) );			ptr += writeNextMem;

		Assert( ptr==sum );
	}

	// assign to components
	{
		UINT j, fileCount;
		List* fileList;

		memset( vars.UNIFAC.memSimParts, 0, simcount * subgroups * sizeof( SimulatedPart ) );
		CONST SubgroupData* subdata0			= ListPtr( SubgroupData, &vars.SubgroupsInternal, 0 );

		for( i=0; i<simcount; ++i ) {
			simulated = ListPtr( SimulatedComponent, &vars.Simulated, i );
			indexed = simulated->data;

			fileList = &indexed->file_parts;
			fileCount = ListSize( fileList );

			SimulatedPart* simparts = vars.UNIFAC.memSimParts + i * subgroups;

			for( j=0; j<fileCount; ++j ) {
				FilePart* part			= ListPtr( FilePart, fileList, j );
				UINT linearIndex		= part->data - subdata0;
				UINT compressedIndex	= vars.UNIFAC.LinearToCompressed[ linearIndex ];

				// right now,just storing counts
				simparts[ compressedIndex ].v_k= part->v_k;
			}

			simulated->simulated_parts = simparts;
		}
	}

	// check if any main group interactions are missing
	{
		UINT m,k;
		INT maxMainGroup;
		
		vars.UNIFAC.numMissing	= 0;
		maxMainGroup		= GetMaxIndexableMainGroup( );

		for( m=0; m<subgroups; ++m ) {
			ComponentPart* pm	= ListPtr( ComponentPart, &vars.UNIFAC.MixCompressedParts, m );
			INT mpart			= pm->data.mainGroup;

			for( k=0; k<subgroups; ++k ) {
				ComponentPart* pk = ListPtr( ComponentPart, &vars.UNIFAC.MixCompressedParts, k );
				INT kpart		  = pk->data.mainGroup;

				if( !IsInteractionPresent( vars.Maingroups[ mpart * ( maxMainGroup+1 ) + kpart ] ) ) {

					if( vars.UNIFAC.numMissing < ARRAYSIZE( vars.UNIFAC.missing ) ) {
						MissingInteraction* missing = vars.UNIFAC.missing + vars.UNIFAC.numMissing;

						missing->sg1 = ListPtr( RenderName, &vars.SubgroupsName, vars.UNIFAC.CompressedToLinear[ m ] );
						missing->sg2 = ListPtr( RenderName, &vars.SubgroupsName, vars.UNIFAC.CompressedToLinear[ k ] );
						missing->mg1 = mpart;
						missing->mg2 = kpart;
					}

					++vars.UNIFAC.numMissing;
				}
			}
		}
	}
}

/// simulation functions now
static VOID UNIFAC_CompositionDependent( UNIFACLiquidPhase* L ) {		// all the temperature independent parameters
	
	UINT j,k,simcount, subgroups;
	SimulatedComponent* simulated;
	IndexedComponent* indexed;

	simcount = ListSize( &vars.Simulated );
	subgroups = ListSize( &vars.UNIFAC.MixCompressedParts );

	L->J_denom = 0.f;
	L->L_denom = 0.f;

	for( j=0; j<simcount; ++j ) {
		simulated = ListPtr( SimulatedComponent, &vars.Simulated, j );
		indexed   = simulated->data;

		FLOAT x_i = L->phase_x_i[ j ];

		L->J_denom += x_i * indexed->r;
		L->L_denom += x_i * indexed->q;

		SimulatedPart* simparts = simulated->simulated_parts;

		for( k=0; k<subgroups; ++k ) {
			ComponentPart* part = ListPtr( ComponentPart, &vars.UNIFAC.MixCompressedParts, k );
			
			FLOAT* eki	= L->eki + j*subgroups + k;
			FLOAT val	= simparts[ k ].v_k * part->data.Q_k / indexed->q;
			*eki		= val;
		}
	}

	for( k=0; k<subgroups; ++k ) {
		FLOAT numerator, denominator;

		numerator = 0.f;
		denominator = 0.f;

		for( j=0; j<simcount; ++j ) {
			simulated = ListPtr( SimulatedComponent, &vars.Simulated, j );
			indexed   = simulated->data;

			FLOAT product = L->phase_x_i[ j ] * indexed->q;
			FLOAT* eki	  = L->eki + j*subgroups + k;

			numerator += product * ( *eki );
			denominator += product;
		}

		FLOAT* thetak = L->thetak + k;
		if( fabsf( denominator ) > FLT_EPSILON )
			 *thetak = numerator / denominator;
		else *thetak = 0.f;
	}
}

static VOID UNIFAC_TemperatureDependent( UNIFACLiquidPhase* L, FLOAT T, BOOL useAltTemp ) {	//

	UINT m,k, subgroups;
	INT maxMainGroup;
	FLOAT T_recip;

	maxMainGroup = GetMaxIndexableMainGroup( );
	subgroups = ListSize( &vars.UNIFAC.MixCompressedParts );
	T_recip = 1.f/T;

	FLOAT* base_tmk, *base_bik, *base_sk;
	if( !useAltTemp ) {
		base_tmk = L->tmk_0;
		base_bik = L->bik_0;
		base_sk = L->sk_0;
	}
	else {
		base_tmk = L->tmk_1;
		base_bik = L->bik_1;
		base_sk = L->sk_1;
	}

	for( m=0; m<subgroups; ++m ) {
		INT mpart = ListPtr( ComponentPart, &vars.UNIFAC.MixCompressedParts, m )->data.mainGroup;

		for( k=0; k<subgroups; ++k ) {
			INT kpart  = ListPtr( ComponentPart, &vars.UNIFAC.MixCompressedParts, k )->data.mainGroup;
			FLOAT* tmk = base_tmk + m*subgroups + k;

			FLOAT amk = vars.Maingroups[ mpart * ( maxMainGroup+1 ) + kpart ].fval;
			*tmk = expf( -amk * T_recip );
		}
	}
	
	// now build b_ik

	UINT i, simcount;
	SimulatedComponent* simulated;

	simcount = ListSize( &vars.Simulated );

	for( i=0; i<simcount; ++i ) {
		simulated = ListPtr( SimulatedComponent, &vars.Simulated, i );

		for( k=0; k<subgroups; ++k ) {
			FLOAT sum = 0.f;

			// transposed compared to reference
			FLOAT* bik = base_bik + i*subgroups + k;

			for( m=0; m<subgroups; ++m ) {

				FLOAT* emi = L->eki + i*subgroups + m;
				FLOAT* tmk = base_tmk + m*subgroups + k;
				sum = sum + ( ( *emi ) * ( *tmk ) );
			}

			*bik = sum;
		}
	}

	// finally, sk (thetam is not temp dependent, hence the different order to the reference)

	for( k=0; k<subgroups; ++k ) {
		FLOAT sum = 0.f;

		FLOAT* sk = base_sk + k;

		for( m=0; m<subgroups; ++m ) {

			FLOAT* thetam = L->thetak + m;
			FLOAT* tmk = base_tmk + m*subgroups + k;

			sum = sum + ( ( *thetam ) * ( *tmk ) );
		}

		*sk = sum;
	}
}

static FLOAT LiquidPhaseActivityCoeff( UNIFACLiquidPhase* L, UINT i, SimulatedComponent* isim, FLOAT T, BOOL useAltTemp ) {
	UNREFERENCED_PARAMETER( T );

	IndexedComponent* indexed;
	indexed = isim->data;

	// combinatorial contribution
	FLOAT lnY_C;
	{
		FLOAT J_i, L_i;

		J_i = indexed->r / L->J_denom;
		L_i = indexed->q / L->L_denom;

		lnY_C = 1.f - J_i + ln( J_i ) - 5.f*indexed->q * ( 1.f - J_i/L_i + ln( J_i/L_i ) );
	}

	// residual contribution
	FLOAT lnY_R;
	{
		UINT k, subgroups;
		subgroups = ListSize( &vars.UNIFAC.MixCompressedParts );

		FLOAT *base_bik, *base_sk;
		if( !useAltTemp ) {
			base_bik = L->bik_0;
			base_sk = L->sk_0;
		}
		else {
			base_bik = L->bik_1;
			base_sk = L->sk_1;
		}

		FLOAT sum = 0.f;

		for( k=0; k<subgroups; ++k ){

			FLOAT* thetak	= L->thetak + k;
			FLOAT* sk		= base_sk + k;
			FLOAT* bik		= base_bik + i*subgroups + k;
			FLOAT* eki		= L->eki + i*subgroups + k;

			FLOAT ratio = *sk;
			if( ratio > FLT_EPSILON )
				ratio = *bik / ratio;
			else continue;	// causes problems

			FLOAT term = ( *thetak ) * ratio - ( *eki ) * ln( ratio );
			sum = sum + term;
		}

		lnY_R = indexed->q * ( 1.f - sum );
	}

	return expf( lnY_C + lnY_R );
}

#if UseBisectionAccel
#define EMIT_BISECTION_ACCEL_NEG 		\
	if( fAccelCounter > 0 ) {			\
		fAccelCounter = 0;				\
		frac = 0.5f;					\
	}									\
	else {								\
		--fAccelCounter;				\
		if( fabsf( fAccelCounter ) > 1.f && frac != 0.9f ) {					\
			frac = FRemapClamped( fAccelCounter, -2.f, -5.f, 0.6f, 0.9f );		\
		}								\
		else {							\
			Assert( frac == 0.5f || frac == 0.9f );	\
		}								\
	}

#define EMIT_BISECTION_ACCEL_POS		\
	if( fAccelCounter < 0 ) {			\
		fAccelCounter = 0;				\
		frac = 0.5f;					\
	}									\
	else {								\
		++fAccelCounter;				\
		if( fabsf( fAccelCounter ) > 1.f && frac != 0.1f ) {					\
			frac = FRemapExtrapolate( fAccelCounter, 2.f, 5.f, 0.4f, 0.1f );	\
		}								\
		else {							\
			Assert( frac == 0.5f || frac == 0.1f );	\
		}								\
	}
#else
#define EMIT_BISECTION_ACCEL_NEG
#define EMIT_BISECTION_ACCEL_POS
#endif

#if MaxAccuracy
#define BPMoveTolerance			0.001f
#define NumVLENewtonIterations	32
#define NumVLEBisections		32
#define NumLLEIterations		32
#else
#define BPMoveTolerance			0.2f
#define NumVLENewtonIterations	8
#define NumVLEBisections		12
#define NumLLEIterations		12
#endif

static FLOAT PureComponentBP( IndexedComponent* i, FLOAT P, FLOAT lnP ) {
	UNREFERENCED_PARAMETER( P );

	if( !i->hasExt ) {

		// ln( Psat ) = A - B/(T+C)
		return i->B / ( i->A - lnP ) - i->C;
	}

	//
	// Newton method
	//

	FLOAT A, B, C, D, E, F, G, H, EF, GH;
	A = i->A;		B = i->B;		C = i->C;
	D = i->D_x_lnT;	E = i->E_x_TF;	F = i->F;
	G = i->G_x_TH;	H = i->H;		
	EF = E*F;		GH = G*H;

	FLOAT u, du_dt, deltaT, TplusC, T = 300.f;		// 300K guess b.p
	UINT n;

	A = A - lnP;

	for( n=0; n<NumVLENewtonIterations; ++n ) {
		FLOAT powRes;

		TplusC	= T+C;
		u		= A - B/TplusC;
		du_dt	= B / (TplusC*TplusC);

		if( D != 0.f ) {
			u		= u + D*ln( T );
			du_dt	= du_dt + D/T;
		}
		if( E != 0.f ) {
			powRes  = powf( T, F );
			u		= u + E*powRes;
			du_dt	= du_dt + EF*powRes/T;
		}
		if( G != 0.f ) {
			powRes	= powf( T, H );
			u		= u + G*powRes;
			du_dt	= du_dt + GH*powRes/T;
		}

		// parallel with x axis, have to stop here and do bisection instead
		if( fabsf( du_dt ) <= FLT_EPSILON )
			break;

		deltaT	= -u/du_dt;
		T		= T + deltaT;

		// converged
		if( fabsf( deltaT ) <= BPMoveTolerance )
			return T;
	}
	// down here, it means no convergance

	//
	// Interval bisection method
	//

	FLOAT a, b, frac;

	frac = 0.5f;
	a = 200.f;
	b = 700.f;

#if UseBisectionAccel
	FLOAT fAccelCounter = 0.f;
#endif

	// 500 / 2^10 ~= width of 0.5 degC

	for( n=0; n<NumVLEBisections; ++n ) {
		T		= a + (b-a)*frac;
		TplusC	= T+C;
		u		= A - B/TplusC;

		if( D != 0.f )
			u		= u + D*ln( T );
		if( E != 0.f )
			u		= u + E*powf( T, F );
		if( G != 0.f )
			u		= u + G*powf( T, H );

		// if we keep having to move one bound, 
		// then it means the solution is probably close to the other one
		// so, increase or decrease frac (accel counter)
		if( u < 0.f ) {
			a = T;
			EMIT_BISECTION_ACCEL_NEG
		}
		else {
			b = T;
			EMIT_BISECTION_ACCEL_POS
		}
	}

	// just use a simple average here always
	return (a+b)*0.5f;
}

static FLOAT IdealSolutionBP( FLOAT P, FLOAT lnP ) {

	UNREFERENCED_PARAMETER( lnP );

	//
	// Newton method
	//

	SimulatedComponent* sim;
	IndexedComponent* i;
	UINT it, simcount;

	simcount = ListSize( &vars.Simulated );

	FLOAT A, B, C, D, E, F, G, H, EF, GH, TplusC, x_i;
	FLOAT pureU, puredu_dt, pureFugacity;
	FLOAT mixU, mixdu_dt, deltaT, guessT, T;
	UINT n;

	guessT = 0.f;

	// first, calculate an initial guess

	for( it=0; it<simcount; ++it ) {
		sim = ListPtr( SimulatedComponent, &vars.Simulated, it );
		i	= sim->data;
		x_i = sim->bulk_x_i;
		if( x_i <= 0.f ) {
			sim->y_i = 0.f;		// compute this up here, it'll be skipped in the code below.
			continue;
		}

		guessT += x_i * i->simt_bp->bpDegC_Or_K;		// (in K)
	}

	T = guessT;

	for( n=0; n<NumVLENewtonIterations; ++n ) {

		// fugacity = sum( x_i * Vapour P expression )
		// derivative = sum( x_i * pure component derivative dP/dT )

		mixU = -P;
		mixdu_dt = 0.f;

		for( it=0; it<simcount; ++it ) {
			sim = ListPtr( SimulatedComponent, &vars.Simulated, it );
			i	= sim->data;
			x_i = sim->bulk_x_i;
			if( x_i <= 0.f )
				continue;

			A = i->A;		B = i->B;		C = i->C;
			D = i->D_x_lnT;	E = i->E_x_TF;	F = i->F;
			G = i->G_x_TH;	H = i->H;
			EF = E*F;		GH = G*H;

			FLOAT powRes;

			TplusC		= T+C;
			pureU		= A - B/TplusC;
			puredu_dt	= B / (TplusC*TplusC);

			if( D != 0.f ) {
				pureU		= pureU + D*ln( T );
				puredu_dt	= puredu_dt + D/T;
			}
			if( E != 0.f ) {
				powRes		= powf( T, F );
				pureU		= pureU + E*powRes;
				puredu_dt	= puredu_dt + EF*powRes/T;
			}
			if( G != 0.f ) {
				powRes		= powf( T, H );
				pureU		= pureU + G*powRes;
				puredu_dt	= puredu_dt + GH*powRes/T;
			}

			pureFugacity	= x_i * expf( pureU );		// quite sad to have to exp here, but must be done
			puredu_dt		= pureFugacity * puredu_dt;	// chain rule
			sim->y_i		= pureFugacity / P;

			mixU		= mixU + pureFugacity;
			mixdu_dt	= mixdu_dt + puredu_dt;
		}

		// parallel with x axis, have to stop here and do bisection instead
		if( fabsf( mixdu_dt ) <= FLT_EPSILON )
			break;

		deltaT	= -mixU/mixdu_dt;
		T		= T + deltaT;

		// converged
		// (technically composition is outdated)
		if( fabsf( deltaT ) <= BPMoveTolerance )
			return T;
	}
	// down here, it means no convergance

	//
	// Interval bisection method
	//

	FLOAT a, b, frac;

	frac = 0.5f;
	a = guessT - 50.f;
	b = guessT + 50.f;

#if UseBisectionAccel
	FLOAT fAccelCounter = 0.f;
#endif

	// 100 / 2^7 ~= width of 0.8 degC

	for( n=0; n<NumVLEBisections; ++n ) {
		
		T		= a + (b-a)*frac;
		mixU	= -P;

		for( it=0; it<simcount; ++it ) {
			sim = ListPtr( SimulatedComponent, &vars.Simulated, it );
			i	= sim->data;
			x_i = sim->bulk_x_i;
			if( x_i <= 0.f )
				continue;

			A = i->A;		B = i->B;		C = i->C;
			D = i->D_x_lnT;	E = i->E_x_TF;	F = i->F;
			G = i->G_x_TH;	H = i->H;	
			EF = E*F;		GH = G*H;

			TplusC	= T+C;
			pureU	= A - B/TplusC;

			if( D != 0.f )
				pureU		= pureU + D*ln( T );
			if( E != 0.f )
				pureU		= pureU + E*powf( T, F );
			if( G != 0.f )
				pureU		= pureU + G*powf( T, H );

			pureFugacity	= x_i * expf( pureU );		// quite sad to have to exp here, but must be done
			sim->y_i		= pureFugacity / P;
			mixU			= mixU + pureFugacity;
		}

		// if we keep having to move one bound, 
		// then it means the solution is probably close to the other one
		// so, increase or decrease frac (accel counter)
		if( mixU < 0.f ) {
			a = T;
			EMIT_BISECTION_ACCEL_NEG
		}
		else {
			b = T;
			EMIT_BISECTION_ACCEL_POS
		}
	}

	// just use a simple average here always
	// (technically composition is outdated)
	T = (a+b)*0.5f;

	return T;
}

FLOAT UNIFACVLLEBP( FLOAT P, FLOAT lnP, BOOL dryOrganics, BOOL pureWater, FLOAT startTKelvinOpt ) {

	UNREFERENCED_PARAMETER( lnP );

	SimulatedComponent* sim;
	IndexedComponent* i;
	UINT it, simcount;

	simcount = ListSize( &vars.Simulated );

	FLOAT x_i;
	FLOAT guessT, T;

	guessT = 0.f;

	// first, calculate an initial guess based on bulk composition
	// also fetch bounds for polarity for an initial estimate at distribution

	FLOAT minPolarity = FLT_MAX, maxPolarity = -FLT_MAX;
	CachedBP* cache;
	UINT numComponentsPresent, itWater;

	numComponentsPresent = 0;
	itWater = UINT_MAX;

	for( it=0; it<simcount; ++it ) {
		sim = ListPtr( SimulatedComponent, &vars.Simulated, it );
		x_i = sim->bulk_x_i;
		if( x_i <= 0.f ) {
			sim->y_i = 0.f;		// do this up here in case we inline some parts of UNIFAC_SinglePhaseBP
			continue;
		}

		i		= sim->data;
		cache	= i->simt_bp;

		++numComponentsPresent;
		if( IS_COMPONENT_WATER( i ) ) {
			Assert( itWater == UINT_MAX );
			itWater = it;
		}

		guessT += x_i * cache->bpDegC_Or_K;		// (in K)

		minPolarity	= fminf( minPolarity, cache->polarity );
		maxPolarity = fmaxf( maxPolarity, fminf( 10.f, cache->polarity ) );	

		// water is a bit of an outlier so clamp the upper bound here
	}

	// no LLE possible, short circuit to single phase
	if( numComponentsPresent <= 1 ) {
		// copy into phase
		for( it=0; it<simcount; ++it ) {
			sim	= ListPtr( SimulatedComponent, &vars.Simulated, it );
			vars.L0.phase_x_i[ it ] = sim->bulk_x_i;
		}

		UNIFAC_CompositionDependent( &vars.L0 );
		return UNIFACSinglePhaseBP( &vars.L0, P, lnP, startTKelvinOpt );
	}

	FLOAT totalMolsL0, totalMolsL1, l0, l1;
	totalMolsL0  = totalMolsL1 = 0.f;

	// trim this, so we don't short circuit with zero denom down below
	minPolarity -= 0.5f;
	maxPolarity += 0.5f;

	// now guess a component distribution
	// take L0 as the less polar phase
	for( it=0; it<simcount; ++it ) {

		// default this to zero so we're not constantly writing the same thing
		vars.UNIFAC.writeNextMols[ it ] = 0.f;

		sim = ListPtr( SimulatedComponent, &vars.Simulated, it );
		x_i = sim->bulk_x_i;
		if( x_i <= 0.f ) {
			vars.L0.phase_x_i[ it ] = 0.f;
			vars.L1.phase_x_i[ it ] = 0.f;
			continue;
		}

		i		= sim->data;
		cache	= i->simt_bp;

		FLOAT frac;
		if( it == itWater ) {
			if( dryOrganics ) {
				l0 = 0.f;		// no water in organic phase
				l1 = x_i;		// all water in polar phase
			}
			else {
				frac = FRemapClamped( cache->polarity, minPolarity, maxPolarity, 1.f, 0.f );
				l0	 = x_i * frac;
				l1	 = x_i * (1.f - frac);
			}
		}
		else {		// component is organic
			if( pureWater ) {
				l0 = x_i;	
				l1 = 0.f;		// no organics in water phase
			}
			else {
				frac = FRemapClamped( cache->polarity, minPolarity, maxPolarity, 1.f, 0.f );
				l0	 = x_i * frac;
				l1	 = x_i * (1.f - frac);
			}
		}

		vars.L0.phase_x_i[ it ] = l0;
		vars.L1.phase_x_i[ it ] = l1;

		totalMolsL0 += l0;
		totalMolsL1 += l1;
	}

	NormalizePhaseComposition( &vars.L0, &totalMolsL0 );
	NormalizePhaseComposition( &vars.L1, &totalMolsL1 );

	if( startTKelvinOpt == UNIFAC_OPT_UNINITALIZED )
		 T = guessT;
	else T = startTKelvinOpt;

	UINT n, nLLE;

	//
	// calculate LLE at temperature, calculate b.p (same for each phase), repeat LLE at new temperature, etc.
	//

	for( n=0; n<NumVLENewtonIterations; ++n ) {

		// calculate LLE at this temperature
		//
		// solution method taken from Chemical Thermodynamics for Process Simulation,
		// which also states that a trivial solution is converged to outside of two phase region
		//
		for( nLLE = 0; nLLE < NumLLEIterations; ++nLLE ) {

			UNIFAC_CompositionDependent( &vars.L0 );
			UNIFAC_TemperatureDependent( &vars.L0, T, FALSE );

			UNIFAC_CompositionDependent( &vars.L1 );
			UNIFAC_TemperatureDependent( &vars.L1, T, FALSE );

			for( it=0; it<simcount; ++it ) {
				sim = ListPtr( SimulatedComponent, &vars.Simulated, it );
				x_i = sim->bulk_x_i;
				if( x_i <= 0.f )
					continue;

				if( it == itWater ) {
					if( dryOrganics ) {
						// vars.UNIFAC.writeNextMols[ it ] = 0.f; // l0 already default inited to zero near the start of this function
						continue;
					}
					// with dryOrganics only, water will be partioned between both phases, but organics are excluded from water phase
					// (i.e. fall through)
				}
				else {
					if( pureWater ) {
						vars.UNIFAC.writeNextMols[ it ] = x_i;
						continue;
					}
					// likewise
				}

				FLOAT l0ActivityCoeff = LiquidPhaseActivityCoeff( &vars.L0, it, sim, T, FALSE );
				FLOAT l1ActivityCoeff = LiquidPhaseActivityCoeff( &vars.L1, it, sim, T, FALSE );

//				FLOAT l0FugacityCoeff = vars.L0.phase_x_i[ it ] * l0ActivityCoeff;
//				FLOAT l1FugacityCoeff = vars.L1.phase_x_i[ it ] * l1ActivityCoeff;

				FLOAT denom = totalMolsL0 * l1ActivityCoeff;
				if( denom <= FLT_EPSILON ) {
					vars.UNIFAC.writeNextMols[ it ] = 0.f;		// in the limit, assume pure
				}
				else {
					l0 = x_i / (1.f + (totalMolsL1 * l0ActivityCoeff) / denom);
					vars.UNIFAC.writeNextMols[ it ] = l0;
				}
			}

			totalMolsL0 = 0.f;
			totalMolsL1 = 0.f;

			// now write in the result to the phase mol fractions
			for( it=0; it<simcount; ++it ) {
				sim = ListPtr( SimulatedComponent, &vars.Simulated, it );
				x_i = sim->bulk_x_i;
				if( x_i <= 0.f )
					continue;

				FLOAT mols = vars.UNIFAC.writeNextMols[ it ];
				l0 = mols;
				l1 = x_i - mols;

				vars.L0.phase_x_i[ it ] = l0;
				vars.L1.phase_x_i[ it ] = l1;

				totalMolsL0 += l0;
				totalMolsL1 += l1;
			}

			NormalizePhaseComposition( &vars.L0, &totalMolsL0 );
			NormalizePhaseComposition( &vars.L1, &totalMolsL1 );
		}

		BOOL isSolutionTrivial = TRUE;
		FLOAT minPresentInL0 = FLT_MAX, minPresentInL1 = FLT_MAX;

		for( it=0; it<simcount; ++it ) {
			sim = ListPtr( SimulatedComponent, &vars.Simulated, it );
			x_i = sim->bulk_x_i;
			if( x_i <= 0.f )
				continue;

			l0 = vars.L0.phase_x_i[ it ];
			l1 = vars.L1.phase_x_i[ it ];

			// see if LLE is predicted or we converged on a trivial solution
			if( isSolutionTrivial )
				isSolutionTrivial = fabsf( l0 - l1 ) < 0.005f;

			if( l0 > FLT_EPSILON )
				minPresentInL0 = fminf( minPresentInL0, l0 );
			if( l1 > FLT_EPSILON )
				minPresentInL1 = fminf( minPresentInL1, l1 );
		}

		// not mentioned in the reference, but sometimes in a single phase region, a solution where one phase is empty is converged on
		if( isSolutionTrivial || ( minPresentInL0 == FLT_MAX ) || ( minPresentInL1 == FLT_MAX ) ) {
			// write in bulk composition, outside of two phase region
			for( it=0; it<simcount; ++it ) {
				sim = ListPtr( SimulatedComponent, &vars.Simulated, it );
				x_i = sim->bulk_x_i;

				vars.L0.phase_x_i[ it ] = x_i;
			}

			UNIFAC_CompositionDependent( &vars.L0 );
			T = UNIFACSinglePhaseBP( &vars.L0, P, lnP, T );
		}

		// this is really dumb, the products of x_i * gamma_i in each liquid phase is the same, but the results from the more polar phase are more stable
		else if( TRUE) {
//			UNIFAC_CompositionDependent( &vars.L0 );
//			T = UNIFACSinglePhaseBP( &vars.L0, P, lnP, T );

			UNIFAC_CompositionDependent( &vars.L1 );
			T = UNIFACSinglePhaseBP( &vars.L1, P, lnP, T );
		}

		// both phases *should* give the same result and it would be best to choose the one that is likely to converge faster
		// in actuality, the results are different and i don't know why, the liquid fugacities are the same 
		else if( minPresentInL1 > minPresentInL0 ) {
			UNIFAC_CompositionDependent( &vars.L1 );
			T = UNIFACSinglePhaseBP( &vars.L1, P, lnP, T );
		}
		else {
			UNIFAC_CompositionDependent( &vars.L0 );
			T = UNIFACSinglePhaseBP( &vars.L0, P, lnP, T );
		}
	}

	return T;
}

static FLOAT UNIFACSinglePhaseBP( UNIFACLiquidPhase* L, FLOAT P, FLOAT lnP, FLOAT startTKelvinOpt ) {

	UNREFERENCED_PARAMETER( lnP );

	SimulatedComponent* sim;
	IndexedComponent* i;
	UINT it, simcount;

	simcount = ListSize( &vars.Simulated );

	FLOAT A, B, C, D, E, F, G, H, EF, GH, TplusC, x_i;
	FLOAT pureU, pureFugacity;
	FLOAT mixU, guessT, T;
	UINT n;

	guessT = 0.f;

	// first, calculate an initial guess

	for( it=0; it<simcount; ++it ) {
		sim = ListPtr( SimulatedComponent, &vars.Simulated, it );
		x_i = L->phase_x_i[ it ];
		if( x_i <= 0.f ) {
			sim->y_i = 0.f;		// compute this up here, it'll be skipped in the code below.
			continue;
		}

		i		= sim->data;
		guessT += x_i * i->simt_bp->bpDegC_Or_K;		// (in K)
	}

	if( startTKelvinOpt == UNIFAC_OPT_UNINITALIZED )
		 T = guessT;
	else T = startTKelvinOpt;

	//
	// Newton method
	//

	{
		FLOAT mixdu_dt, puredu_dt, deltaT;
		FLOAT stepDir, TStepped, pureUStepped, TplusCStepped, pureFugacityStepped;

		// go in the direction we expect (not a big source of error anyway)
		stepDir = -0.25f; // copysignf( 0.25f, vars.UNIFAC.prevBPDeviation );

		for( n=0; n<NumVLENewtonIterations; ++n ) {

			// fugacity = sum( a_i * x_i * Vapour P expression )
			// derivative dP/dT is evaluated numerically by stepping in the direction we expect the solution to move

			mixU = -P;
			mixdu_dt = 0.f;

			TStepped = T + stepDir;

			// fill out normal and alternative (stepped) temperature parameters
			UNIFAC_TemperatureDependent( L, T, FALSE );
			UNIFAC_TemperatureDependent( L, TStepped, TRUE );

			for( it=0; it<simcount; ++it ) {
				sim = ListPtr( SimulatedComponent, &vars.Simulated, it );
				i	= sim->data;
				x_i = L->phase_x_i[ it ];
				if( x_i <= 0.f )
					continue;

				A = i->A;		B = i->B;		C = i->C;
				D = i->D_x_lnT;	E = i->E_x_TF;	F = i->F;
				G = i->G_x_TH;	H = i->H;
				EF = E*F;		GH = G*H;

				FLOAT powRes, powResStepped;

				TplusC			= T+C;
				TplusCStepped	= TStepped+C;

				pureU			= A - B/TplusC;
				pureUStepped	= A - B/TplusCStepped;

				if( D != 0.f ) {
					pureU		 = pureU + D*ln( T );
					pureUStepped = pureUStepped + D*ln( TStepped );
				}
				if( E != 0.f ) {
					powRes		  = powf( T, F );
					powResStepped = powf( TStepped, F );
					pureU		  = pureU + E*powRes;
					pureUStepped  = pureUStepped + E*powResStepped;
				}
				if( G != 0.f ) {
					powRes		  = powf( T, H );
					powResStepped = powf( TStepped, H );
					pureU		  = pureU + G*powRes;
					pureUStepped  = pureUStepped + G*powResStepped;
				}

				pureFugacity		= x_i * expf( pureU );
				pureFugacityStepped = x_i * expf( pureUStepped );

				pureFugacity		= pureFugacity * LiquidPhaseActivityCoeff( L, it, sim, T, FALSE );
				pureFugacityStepped = pureFugacityStepped * LiquidPhaseActivityCoeff( L, it, sim, TStepped, TRUE );

				// numerical derivative
				puredu_dt		= ( pureFugacityStepped - pureFugacity ) / stepDir;
				sim->y_i		= pureFugacity / P;

				mixU		= mixU + pureFugacity;
				mixdu_dt	= mixdu_dt + puredu_dt;
			}

			// parallel with x axis, have to stop here and do bisection instead
			if( fabsf( mixdu_dt ) <= FLT_EPSILON )
				break;

			deltaT	= -mixU/mixdu_dt;
			T		= T + deltaT;

			// converged
			// (technically composition is outdated)
			if( fabsf( deltaT ) <= BPMoveTolerance )
				return T;
		}
	}
	// down here, it means no convergance

	//
	// Interval bisection method
	//

	FLOAT a, b, frac;

	frac = 0.5f;
	a = guessT - 50.f;
	b = guessT + 50.f;

#if UseBisectionAccel
	FLOAT fAccelCounter = 0.f;
#endif

	// 100 / 2^7 ~= width of 0.8 degC

	for( n=0; n<NumVLEBisections; ++n ) {

		T		= a + (b-a)*frac;
		mixU	= -P;

		UNIFAC_TemperatureDependent( L, T, FALSE );

		for( it=0; it<simcount; ++it ) {
			sim = ListPtr( SimulatedComponent, &vars.Simulated, it );
			i	= sim->data;
			x_i = L->phase_x_i[ it ];
			if( x_i <= 0.f )
				continue;

			A = i->A;		B = i->B;		C = i->C;
			D = i->D_x_lnT;	E = i->E_x_TF;	F = i->F;
			G = i->G_x_TH;	H = i->H;	
			EF = E*F;		GH = G*H;

			TplusC	= T+C;
			pureU	= A - B/TplusC;

			if( D != 0.f )
				pureU		= pureU + D*ln( T );
			if( E != 0.f )
				pureU		= pureU + E*powf( T, F );
			if( G != 0.f )
				pureU		= pureU + G*powf( T, H );

			pureFugacity	= LiquidPhaseActivityCoeff( L, it, sim, T, FALSE ) * x_i * expf( pureU );
			sim->y_i		= pureFugacity / P;
			mixU			= mixU + pureFugacity;
		}

		// if we keep having to move one bound, 
		// then it means the solution is probably close to the other one
		// so, increase or decrease frac (accel counter)
		if( mixU < 0.f ) {
			a = T;
			EMIT_BISECTION_ACCEL_NEG 
		}
		else {
			b = T;
			EMIT_BISECTION_ACCEL_POS
		}
	}

	// just use a simple average here always
	// (technically composition is outdated)
	T = (a+b)*0.5f;

	return T;
}

static VOID NormalizePhaseComposition( UNIFACLiquidPhase* L, FLOAT* outSum ) {

	UINT i,count;
	FLOAT liqSum;

	count  = ListSize( &vars.Simulated );

	// have to calculate sum ourself
	if( !outSum || ( *outSum == UNIFAC_OPT_UNINITALIZED ) ) {
		liqSum = 0.f;
		
		for( i=0; i<count; ++i ) {
			liqSum = liqSum + L->phase_x_i[ i ];
		}

		if( outSum )
			*outSum = liqSum;
	}
	else {
		liqSum = *outSum;
	}

	if( liqSum <= FLT_EPSILON )
		return;

	for( i=0; i<count; ++i ) {
		L->phase_x_i[ i ] = L->phase_x_i[ i ] / liqSum;
	}
}

static VOID NormalizeVapourComposition( ) {
	
	UINT i,count;
	SimulatedComponent* simulated;
	FLOAT vapSum;

	count = ListSize( &vars.Simulated );
	vapSum = 0.f;

	for( i=0; i<count; ++i ) {
		simulated = ListPtr( SimulatedComponent, &vars.Simulated, i );
		vapSum = vapSum +simulated->y_i;
	}

	if( vapSum <= FLT_EPSILON ) {
		Assert( FALSE );
		return;
	}

	for( i=0; i<count; ++i ) {
		simulated = ListPtr( SimulatedComponent, &vars.Simulated, i );
		simulated->y_i = simulated->y_i / vapSum;
	}
}

static VOID AllocGraphEntries( LineID id, GraphLine* tmp, BOOL altYAxis ) {

	tmp->id			= id;
	tmp->renderSlot = GraphIDToRenderSlot( id );
	tmp->altYAxis	= altYAxis;

	vars.GraphLines.size += 2;

	*ListPtr( GraphLine, &vars.GraphLines, id ) = *tmp;
	*ListPtr( GraphLine, &vars.GraphLines, id + LINE_COMPLEMENT ) = *tmp;
}

static GraphLine* GetGraphLine( LineID id ) {

	GraphLine* gl0 = ListPtr( GraphLine, &vars.GraphLines, id );
	GraphLine* gl1 = ListPtr( GraphLine, &vars.GraphLines, id + LINE_COMPLEMENT );

	GraphLine* gl = gl0->inUse ? gl1 : gl0;
	Assert( !gl->inUse );
	Assert( gl->id == id );

	// clear the contents, we're going to rebuild them
	ListClearMaintainAlloc( &gl->points, LIST_PRIORITY_BACK );
	gl->maxYVal = -FLT_MAX;
	gl->minYVal = FLT_MAX;

	gl->inUse = TRUE;
	gl->simCounter = vars.LocalSimulation;

	//
	return gl;
}

static VOID RecordToGraphLine( GraphLine* gl, PointF* point ) {
	gl->maxYVal = fmaxf( gl->maxYVal, point->Y );
	gl->minYVal = fminf( gl->minYVal, point->Y );

	ListPushBack( &gl->points, 16, LIST_PRIORITY_BACK, point );
}

static VOID FlushGraphLine( GraphPaper* paper, GraphLine* gl ) {

	GraphLine* elem, **pelem;

	pelem = ListPtr( GraphLine*, &paper->lines, gl->renderSlot );
	elem  = *pelem;

	// (this is already in a lock)
	if( elem )
		elem->inUse = FALSE;

	*pelem = gl;
}

static VOID OnAcquireGraphLock( GraphPaper* paper, BOOL* needsClear ) {

	// looks weird - GraphPaper stores all the simulation results,
	// so this is a sensible place to do this
	paper->rnumMissing = vars.UNIFAC.numMissing;
	if( vars.UNIFAC.numMissing > 0 ) {
		UINT clampedMissing = vars.UNIFAC.numMissing;
		if( clampedMissing > ARRAYSIZE( vars.UNIFAC.missing ) )
			clampedMissing = ARRAYSIZE( vars.UNIFAC.missing );

		memcpy_s( paper->rmissing, sizeof( paper->rmissing ), vars.UNIFAC.missing, sizeof( MissingInteraction ) * clampedMissing );
	}

	if( !( *needsClear ) )
		return;

	UINT i, count;
	GraphLine* elem, **pelem;
	List* list;

	list	= &paper->lines;
	count	= ListSize( list );

	// if the graph line is not up to date, clear it
	for( i=0; i<count; ++i ) {
		pelem = ListPtr( GraphLine*, list, i );
		elem = *pelem;
		if( !elem )
			continue;

		if( elem->simCounter != vars.LocalSimulation ) {
			elem->inUse = FALSE;
			*pelem = NULL;
		}
	}

	*needsClear = FALSE;
}

static VOID ComputeVLE( SimulatedComponent* coi, UINT coiIndex, FLOAT initialWeight, FLOAT initialMols, FLOAT P, FLOAT lnP, BOOL* needsClearVLE ) {
	UNREFERENCED_PARAMETER( initialWeight );
	UNREFERENCED_PARAMETER( coiIndex );

	GraphLine* ideal_xt, *ideal_yt, *UNIFAC_xt, *UNIFAC_yt;

	//
	// first, get the graphs
	// do it up here so we'll clear the VLE plot if we don't have a valid VLE to plot (e.g. only 1 component)
	//

	if( ( vars.LocalCompute & COMPUTE_IDEAL_VLE ) && !( vars.SimulationComputed & COMPUTE_IDEAL_VLE ) ) {
		ideal_xt = GetGraphLine( IDEAL_VLE_T_Xa );
		ideal_yt = GetGraphLine( IDEAL_VLE_T_Ya );
	}
	else {
		ideal_xt = NULL;
		ideal_yt = NULL;
	}

	// NOTE: if you acquire a graph line, you must flush it!!
	if( ( vars.LocalCompute & COMPUTE_UNIFAC_VLE ) && !( vars.SimulationComputed & COMPUTE_UNIFAC_VLE ) ) {
		UNIFAC_xt = GetGraphLine( UNIFAC_VLE_T_Xa );
		UNIFAC_yt = GetGraphLine( UNIFAC_VLE_T_Ya );
	}
	else {
		UNIFAC_xt = NULL;
		UNIFAC_yt = NULL;
	}

	if( !ideal_xt && !UNIFAC_xt )
		return;
	
	//
	// LLE options
	//
	BOOL VLLE, dryOrganicPhase, pureWaterPhase;
	BOOL hasOrganics, hasWater;

	UNIFAC_CanUseVLLEOptions( &hasOrganics, &hasWater );

	VLLE = vars.LocalVLLE;
	dryOrganicPhase = hasOrganics && vars.LocalDryOrganics;
	pureWaterPhase = hasWater && vars.LocalPureWater;

	//
	//
	//
	UINT i, simcount;
	SimulatedComponent *simulated;

	simcount = ListSize( &vars.Simulated );

	FLOAT nonCOIMolSum = 0.f;

	for( i=0; i<simcount; ++i ) {
		simulated = ListPtr( SimulatedComponent, &vars.Simulated, i );
		if( simulated == coi )
			continue;

		nonCOIMolSum += simulated->mols;
	}

	// must have at least 1 other component in the simulation
	if( coi && ( nonCOIMolSum > FLT_EPSILON ) ) {
		CONST FLOAT CutoffLow		= 0.1f;
		CONST FLOAT CutoffHigh		= 0.9f;
		CONST FLOAT CoarseStepSize	= 1.f/100.f;
		CONST FLOAT FineStepSize	= CoarseStepSize / 5.f;
		CONST UINT MaximumRecord	= 8 + ( UINT ) ( roundf( CutoffLow/FineStepSize ) + roundf( CutoffHigh/FineStepSize ) + roundf( (CutoffHigh-CutoffLow)/CoarseStepSize ) );	

		for( UINT thermoModel = 0; thermoModel < NUM_THERMO_MODELS; ++thermoModel ) {

			GraphLine* x_t, *y_t;
			if( thermoModel == MODEL_IDEAL ) {
				x_t = ideal_xt;
				y_t = ideal_yt;
			}
			else {
				x_t = UNIFAC_xt;
				y_t = UNIFAC_yt;
			}

			if( !x_t )
				continue;

			ListReserve( &x_t->points,	MaximumRecord, LIST_PRIORITY_BACK, FALSE );
			ListReserve( &y_t->points,	MaximumRecord, LIST_PRIORITY_BACK, FALSE );

			PointF dataPoint;
			FLOAT coiXi = 0.f;
			FLOAT prev0PlateBPKelvin = UNIFAC_OPT_UNINITALIZED;

			while( coiXi < 1.f ) {

				// setup compositions
				coi->bulk_x_i = coiXi;

				for( i=0; i<simcount; ++i ) {
					simulated = ListPtr( SimulatedComponent, &vars.Simulated, i );
					if( simulated == coi )
						continue;

					// hold other components in fixed proportion while COI is varied
					simulated->bulk_x_i = ( simulated->mols / nonCOIMolSum ) * ( 1.f - coiXi );
				}

				dataPoint.X = FClamp( 100.f * coiXi, 0.f, 100.f );

				FLOAT bp = prev0PlateBPKelvin;

				for( UINT plate=0; plate < vars.LocalPlates; ++plate ) {
					if( thermoModel == MODEL_IDEAL ) {
						dataPoint.Y = IdealSolutionBP( P, lnP ) - 273.15f;
					}
					else if( VLLE ) {
						bp = UNIFACVLLEBP( P, lnP, dryOrganicPhase, pureWaterPhase, bp );
//						dataPoint.X = FClamp( 100.f * vars.L0.phase_x_i[ coiIndex ], 0.f, 100.f );
						dataPoint.Y = bp - 273.15f;
					}
					else {
						// copy into phase
						for( i=0; i<simcount; ++i ) {
							simulated	= ListPtr( SimulatedComponent, &vars.Simulated, i );
							vars.L0.phase_x_i[ i ] = simulated->bulk_x_i;
						}

						UNIFAC_CompositionDependent( &vars.L0 );
						bp = UNIFACSinglePhaseBP( &vars.L0, P, lnP, bp );
						dataPoint.Y = bp - 273.15f;
					}

					if( plate == 0 )
						prev0PlateBPKelvin = bp;

					NormalizeVapourComposition( );
					
					if( plate < (vars.LocalPlates-1) ) {
						for( i=0; i<simcount; ++i ) {
							simulated = ListPtr( SimulatedComponent, &vars.Simulated, i );
							simulated->bulk_x_i = simulated->y_i;
						}
					}
				}

				RecordToGraphLine( x_t, &dataPoint );

				dataPoint.X = FClamp( 100.f * coi->y_i, 0.f, 100.f );
				RecordToGraphLine( y_t, &dataPoint );

				// near infinite dilution, advance slowly
				if( coiXi <= CutoffLow )
					coiXi += FineStepSize;

				// other boundary case
				else if( coiXi >= CutoffHigh )
					coiXi += FineStepSize;

				else coiXi += CoarseStepSize;
			}

			// add pure component BP
			dataPoint.X = 100.f;
			dataPoint.Y = coi->data->simt_bp->bpDegC_Or_K - 273.15f;
			RecordToGraphLine( x_t, &dataPoint );
			RecordToGraphLine( y_t, &dataPoint );
		}
	}

	// if we can write the results right now, do that
	if( TryAcquireSRWLockExclusive( &gUI.VLE.lock ) ) {
		if( ideal_xt ) {
			FlushGraphLine( &gUI.VLE, ideal_xt );
			FlushGraphLine( &gUI.VLE, ideal_yt );
		}
		if( UNIFAC_xt ) {
			FlushGraphLine( &gUI.VLE, UNIFAC_xt );
			FlushGraphLine( &gUI.VLE, UNIFAC_yt );
		}

		// this should not catch anything
		OnAcquireGraphLock( &gUI.VLE, needsClearVLE );

		ReleaseSRWLockExclusive( &gUI.VLE.lock );
	}
	// else, we'll do some more computations and flush later
	else {
		if( ideal_xt ) {
			ListPushBack( &vars.VLELinesPending, LINE_VLE_COUNT*NUM_THERMO_MODELS, LIST_PRIORITY_BACK, &ideal_xt );
			ListPushBack( &vars.VLELinesPending, LINE_VLE_COUNT*NUM_THERMO_MODELS, LIST_PRIORITY_BACK, &ideal_yt );
		}
		if( UNIFAC_xt ) {
			ListPushBack( &vars.VLELinesPending, LINE_VLE_COUNT*NUM_THERMO_MODELS, LIST_PRIORITY_BACK, &UNIFAC_xt );
			ListPushBack( &vars.VLELinesPending, LINE_VLE_COUNT*NUM_THERMO_MODELS, LIST_PRIORITY_BACK, &UNIFAC_yt );
		}
	}

	// restore x_i
	for( i=0; i<simcount; ++i ) {
		simulated = ListPtr( SimulatedComponent, &vars.Simulated, i );
		simulated->bulk_x_i = simulated->mols / initialMols;
	}
}

static VOID RecordData( DataRecorder* dr, FLOAT bpInK, FLOAT mixtureWeight, FLOAT mixtureMols, FLOAT vapourStepWeight ) {
	UNREFERENCED_PARAMETER( mixtureMols );

	dr->MolsSinceRecord = 0.f;

	PointF point;
	point.X = FClamp( 100.f * ( ( dr->initialWeight - mixtureWeight ) / dr->initialWeight ), 0.f, 100.f );

	// temperature against wt% distilled
	point.Y = bpInK - 273.15f;
	RecordToGraphLine( dr->t, &point );

	SimulatedComponent* coi = dr->coi;
	if( !coi )
		return;

	FLOAT MW = coi->data->MW;
	FLOAT COIWtInResidue = coi->mols * MW;
	FLOAT COIWtInDistillate = dr->initialCOIWeight - COIWtInResidue;

	// wt% in residue against wt% distilled (purity)
	if( mixtureWeight > FLT_EPSILON ) {
		point.Y = FClamp( 100.f * ( COIWtInResidue / mixtureWeight ), 0.f, 100.f );
		RecordToGraphLine( dr->xwt, &point );
	}

	// wt% in vapour against wt% distilled (purity)
	if( vapourStepWeight > FLT_EPSILON ) {
		point.Y = FClamp( 100.f * coi->data->MW * ( coi->y_i / vapourStepWeight ), 0.f, 100.f );
		RecordToGraphLine( dr->ywt, &point );
	}

	// wt% in distillate against wt% distilled (recovery)
	point.Y = FClamp( 100.f * ( COIWtInDistillate / dr->initialCOIWeight ), 0.f, 100.f );
	RecordToGraphLine( dr->recovery, &point );

	FLOAT DistillateWt = dr->initialWeight - mixtureWeight;
	if( DistillateWt > FLT_EPSILON ) {
		// wt% in distillate against wt% distilled (purity)
		point.Y = FClamp( 100.f * ( COIWtInDistillate / DistillateWt ), 0.f, 100.f );
		RecordToGraphLine( dr->dstlwt, &point );
	}
}

static VOID RunSimulation( SimulatedComponent* coi, UINT coiIndex, FLOAT initialWeight, FLOAT initialMols, FLOAT P, FLOAT lnP, BOOL* needsClearDistillation ) {		// initial mols is always 1.0
	UNREFERENCED_PARAMETER( coiIndex );

	UINT i, simcount;
	IndexedComponent* indexed;
	SimulatedComponent *simulated;
	DataRecorder dr;

	BOOL computeIdeal, computeUNIFAC;
	computeIdeal = ( vars.LocalCompute & COMPUTE_IDEAL_SIMULATION ) && !( vars.SimulationComputed & COMPUTE_IDEAL_SIMULATION );
	computeUNIFAC = ( vars.LocalCompute & COMPUTE_UNIFAC_SIMULATION ) && !( vars.SimulationComputed & COMPUTE_UNIFAC_SIMULATION );

	if( !computeIdeal && !computeUNIFAC )
		return;

	simcount = ListSize( &vars.Simulated );

	dr.coi				= coi;
	dr.initialWeight	= initialWeight;
	dr.initialMols		= initialMols;

	if( coi )
		 dr.initialCOIWeight = coi->mols * coi->data->MW;
	else dr.initialCOIWeight = 0.f;

	// LLE options
	BOOL VLLE, dryOrganicPhase, pureWaterPhase;
	BOOL hasOrganics, hasWater;

	UNIFAC_CanUseVLLEOptions( &hasOrganics, &hasWater );

	VLLE = vars.LocalVLLE;
	dryOrganicPhase = hasOrganics && vars.LocalDryOrganics;
	pureWaterPhase = hasWater && vars.LocalPureWater;

	CONST FLOAT CoarseStepSize		= initialMols / 200.f;		// mols
	CONST FLOAT CoarseMolsRecord	= initialMols / 20.f;
	CONST FLOAT CoarseFineCutoff	= initialMols * 0.2f;		// solution becomes unstable near the end
	CONST FLOAT FineStepSize		= CoarseStepSize / 5.f;		// mols
	CONST FLOAT FineMolsRecord		= FineStepSize;
	CONST UINT MaximumRecord		= 8 + ( UINT ) ( roundf( ( initialMols-CoarseFineCutoff ) / CoarseMolsRecord ) + roundf( ( CoarseFineCutoff ) / FineMolsRecord ) );	

	for( UINT thermoModel = 0; thermoModel < NUM_THERMO_MODELS; ++thermoModel ) {
		if( thermoModel == MODEL_IDEAL ) {
			if( !computeIdeal )
				continue;

			dr.t		= GetGraphLine( IDEAL_SIM_T );				// all these record before component depletion
			dr.xwt		= GetGraphLine( IDEAL_SIM_COI_XWT );		// 
			dr.ywt		= GetGraphLine( IDEAL_SIM_COI_YWT );		// 
			dr.recovery	= GetGraphLine( IDEAL_SIM_COI_RECOVERY );	// 
			dr.dstlwt	= GetGraphLine( IDEAL_SIM_COI_DSTLWT );		// 
		}
		else {
			if( !computeUNIFAC )
				continue;

			dr.t		= GetGraphLine( UNIFAC_SIM_T );				// 
			dr.xwt		= GetGraphLine( UNIFAC_SIM_COI_XWT );		// 
			dr.ywt		= GetGraphLine( UNIFAC_SIM_COI_YWT );		// 
			dr.recovery	= GetGraphLine( UNIFAC_SIM_COI_RECOVERY );	// 
			dr.dstlwt	= GetGraphLine( UNIFAC_SIM_COI_DSTLWT );	// 
		}
		dr.MolsSinceRecord = 0.f;

		ListReserve( &dr.t->points,			MaximumRecord, LIST_PRIORITY_BACK, FALSE );
		ListReserve( &dr.xwt->points,		MaximumRecord, LIST_PRIORITY_BACK, FALSE );
		ListReserve( &dr.ywt->points,		MaximumRecord, LIST_PRIORITY_BACK, FALSE );
		ListReserve( &dr.recovery->points,	MaximumRecord, LIST_PRIORITY_BACK, FALSE );
		ListReserve( &dr.dstlwt->points,	MaximumRecord, LIST_PRIORITY_BACK, FALSE );

		FLOAT PrevMixWeight = initialWeight;
		FLOAT PrevMixMols	= initialMols;	// 1.0
		UINT numStepsRan	= 0;

		FLOAT prev0PlateBPKelvin = UNIFAC_OPT_UNINITALIZED;

		while( TRUE ) {

			// start at previous first plate boiling point
			FLOAT bp = prev0PlateBPKelvin;
			
			// this also drops in vapour composition
			for( UINT plate=0; plate < vars.LocalPlates; ++plate ) {
				if( thermoModel == MODEL_IDEAL ) {
					bp = IdealSolutionBP( P, lnP );
				}
				else if( VLLE ) {
					bp = UNIFACVLLEBP( P, lnP, dryOrganicPhase, pureWaterPhase, bp );
				}
				else {
					// copy into phase
					for( i=0; i<simcount; ++i ) {
						simulated	= ListPtr( SimulatedComponent, &vars.Simulated, i );
						vars.L0.phase_x_i[ i ] = simulated->bulk_x_i;
					}

					UNIFAC_CompositionDependent( &vars.L0 );
					bp = UNIFACSinglePhaseBP( &vars.L0, P, lnP, bp );
				}

				if( plate == 0 )
					prev0PlateBPKelvin = bp;	// save for next time step

				NormalizeVapourComposition( );

				if( plate < (vars.LocalPlates-1) ) {
					for( i=0; i<simcount; ++i ) {
						simulated = ListPtr( SimulatedComponent, &vars.Simulated, i );
						simulated->bulk_x_i = simulated->y_i;
					}
				}
			}

			FLOAT StepSize, MolsRecord;

			BOOL UseFineSteps = PrevMixMols < CoarseFineCutoff;
			if( UseFineSteps ) {
				StepSize = FineStepSize;
				MolsRecord = FineMolsRecord;
			}
			else {
				StepSize = CoarseStepSize;
				MolsRecord = CoarseMolsRecord;
			}

			FLOAT mols, y_i, vapourStepWeight = 0.f;

			// we want to deplete the liquid composition by IdealStepSize mols in total
			// each component will be depleted by y_i * step size
			// 
			// we need to clamp step size to respect material balance (imagine using a big step size for example)
			for( i=0; i<simcount; ++i ) {
				simulated	= ListPtr( SimulatedComponent, &vars.Simulated, i );
				indexed		= simulated->data;
				mols		= simulated->mols;
				y_i			= simulated->y_i;

				vapourStepWeight = vapourStepWeight + y_i * indexed->MW;

				FLOAT nextMols = mols - y_i * StepSize;
				if( nextMols <= 0.f ) {

					// solve StepSize in the above equation for nextMols = 0

					FLOAT WishStepSize = mols / y_i + 0.001f;
					StepSize = fminf( StepSize, WishStepSize );
				}
			}

			// less than 2 - because some lines require at least one step before they start recording (e.g. distillate purity)
			if( ( numStepsRan<2 ) || dr.MolsSinceRecord >= MolsRecord ) {
				RecordData( &dr, bp, PrevMixWeight, PrevMixMols, vapourStepWeight );
			}

			FLOAT mixWeight = 0.f;
			FLOAT mixMols   = 0.f;

			// now deplete components
			for( i=0; i<simcount; ++i ) {
				simulated	= ListPtr( SimulatedComponent, &vars.Simulated, i );
				indexed		= simulated->data;
				mols		= simulated->mols;
				y_i			= simulated->y_i;

				FLOAT nextMols  = fmaxf( 0.f, mols - y_i * StepSize );
				simulated->mols = nextMols;

				mixWeight = mixWeight + nextMols * indexed->MW;
				mixMols   = mixMols + nextMols;
			}

			if( mixMols <= FLT_EPSILON ) {
				RecordData( &dr, bp, mixWeight, mixMols, vapourStepWeight );
				break;
			}

			// compute next composition
			for( i=0; i<simcount; ++i ) {
				simulated	= ListPtr( SimulatedComponent, &vars.Simulated, i );
				simulated->bulk_x_i = simulated->mols / mixMols;
			}

			dr.MolsSinceRecord += StepSize;

			// must update this for VLLE with depleted components
			if( dryOrganicPhase || pureWaterPhase ) {
				UNIFAC_CanUseVLLEOptions( &hasOrganics, &hasWater );

				dryOrganicPhase = hasOrganics && vars.LocalDryOrganics;
				pureWaterPhase = hasWater && vars.LocalPureWater;
			}

			++numStepsRan;
			PrevMixWeight = mixWeight;
			PrevMixMols = mixMols;
		}

		Assert( numStepsRan>0 );	// ??

		// are we gonna do another iteration? if so, restore
		if( thermoModel < (NUM_THERMO_MODELS-1) ) {

			for( i=0; i<simcount; ++i ) {
				simulated	= ListPtr( SimulatedComponent, &vars.Simulated, i );
				simulated->mols = simulated->backupMols;
				simulated->bulk_x_i  = simulated->mols / initialMols;
			}
		}

		ListPushBack( &vars.DistillationLinesPending, LINE_DISTILLATION_COUNT*NUM_THERMO_MODELS, LIST_PRIORITY_BACK, &dr.t );
		ListPushBack( &vars.DistillationLinesPending, LINE_DISTILLATION_COUNT*NUM_THERMO_MODELS, LIST_PRIORITY_BACK, &dr.xwt );
		ListPushBack( &vars.DistillationLinesPending, LINE_DISTILLATION_COUNT*NUM_THERMO_MODELS, LIST_PRIORITY_BACK, &dr.ywt );
		ListPushBack( &vars.DistillationLinesPending, LINE_DISTILLATION_COUNT*NUM_THERMO_MODELS, LIST_PRIORITY_BACK, &dr.recovery );
		ListPushBack( &vars.DistillationLinesPending, LINE_DISTILLATION_COUNT*NUM_THERMO_MODELS, LIST_PRIORITY_BACK, &dr.dstlwt );
	}

	// if we can write the results right now, do that
	if( TryAcquireSRWLockExclusive( &gUI.Distillation.lock ) ) {
		UINT count = ListSize( &vars.DistillationLinesPending );
		for( i=0; i<count; ++i ) {
			FlushGraphLine( &gUI.Distillation, *ListPtr( GraphLine*, &vars.DistillationLinesPending, i ) );
		}

		// this should not catch anything
		OnAcquireGraphLock( &gUI.Distillation, needsClearDistillation );

		ReleaseSRWLockExclusive( &gUI.Distillation.lock );
		ListClearMaintainAlloc( &vars.DistillationLinesPending, LIST_PRIORITY_BACK );
	}
	// else, just leave DistillationLinesPending hanging
}

static VOID AddToSimulatedList( IndexedComponent* indexed, FLOAT weight ) {

#if UNIFAC_TEST
	if( !wcscmp( indexed->name.str, L"C7 (heptane)" ) ) 
		;
	else if( !wcscmp( indexed->name.str, L"Diethylamine" ) )
		;
	else return;
#endif

	SimulatedComponent tmp;

	// add to simulation list, will normalise later
	tmp.data = indexed;
	tmp.mols  = weight;
	// tmp.x_i, y_i, backupMols
	tmp.simulated_parts = NULL;		// will assign and build later

	ListPushBack( &vars.Simulated, 8, LIST_PRIORITY_BACK, &tmp );
}

static DWORD WINAPI SimulationThread( LPVOID lpParam ) {
	UNREFERENCED_PARAMETER( lpParam );

	while( TRUE ) {
		WaitForSingleObject( gSim.hSimulationEvent, INFINITE );

		IndexedComponent* indexed;
		SimulatedComponent* simulated;
		BOOL needsCompute, needsClearDistillation, needsClearVLE;
		UINT i, count;
		INT sumWeight;

		needsClearDistillation = FALSE;
		needsClearVLE = FALSE;

		AcquireSRWLockShared( &gSim.ReqSimulationLock );
		{
			if( gSim.ReqSimulation == SIMULATION_PENDING_SHUTDOWN ) {
				ReleaseSRWLockShared( &gSim.ReqSimulationLock );
				break;
			}

			needsCompute = ( gSim.ReqSimulation != vars.LocalSimulation ) || ( ( gSim.ReqCompute & vars.SimulationComputed ) != gSim.ReqCompute );

			if( needsCompute ) {
				if( gSim.ReqSimulation != vars.LocalSimulation ) {
					vars.SimulationComputed = COMPUTE_NONE;
					needsClearDistillation = TRUE;
					needsClearVLE = TRUE;
				}
				// otherwise, we can hold onto our previous computations since the simulation did not change
				// the user just asked to see more stuff

				vars.LocalSimulation	= gSim.ReqSimulation;
				vars.LocalPressure		= gSim.ReqSimP;
				vars.LocalCOI			= gSim.ReqCOI;
				vars.LocalPlates		= gSim.ReqPlates;
				vars.LocalCompute		= ( RequestedComputation ) ( gSim.ReqCompute | vars.SimulationComputed );		// (the or doesn't really matter here)
				vars.LocalVLLE			= gSim.ReqVLLE;
				vars.LocalDryOrganics	= gSim.ReqDryOrganics;
				vars.LocalPureWater		= gSim.ReqPureWater;

				
				// would be better to have some of this outside of lock, but not a big deal

				ListClearMaintainAlloc( &vars.Simulated, LIST_PRIORITY_BACK );
				
				count = ListSize( &gSim.Indexed );
				sumWeight = 0;

				for( i=0; i<count; ++i ) {
					if( i == gSim.ReqBalanceComponent )
						continue;

					indexed = ListPtr( IndexedComponent, &gSim.Indexed, i );
					if( indexed->input_weight > 0 ) {
						sumWeight = sumWeight + indexed->input_weight;
						AddToSimulatedList( indexed, indexed->input_weight );
					}
				}
				
				if( gSim.ReqBalanceComponent >= 0 && gSim.ReqBalanceComponent < count && sumWeight < 100 ) {
					indexed = ListPtr( IndexedComponent, &gSim.Indexed, gSim.ReqBalanceComponent );
					AddToSimulatedList( indexed, 100.f - sumWeight );
					sumWeight = 100;
				}

				// for simulated components
				needsCompute	  = sumWeight > 0;
			}
		}
		ReleaseSRWLockShared( &gSim.ReqSimulationLock );

		count = ListSize( &vars.Simulated );

		if( !needsCompute && !needsClearDistillation && !needsClearVLE ) 
			continue;

		if( needsCompute ) {
			FLOAT fSumMoles	 = 0.f;

			// now convert the weights to mol fracs

			for( i=0; i<count; ++i ) {
				simulated = ListPtr( SimulatedComponent, &vars.Simulated, i );
				indexed   = simulated->data;

				// no need to normalise to weight directly since we do that below
				FLOAT mols = simulated->mols / indexed->MW;

				simulated->mols = mols;
				fSumMoles = fSumMoles + mols;
			}

			for( i=0; i<vars.SubGroup_MaxIndexable+1; ++i ) {
				vars.UNIFAC.MixLinearParts[ i ].v_k = 0;
			}

			CONST IndexedComponent* indexeddata0	= ListPtr( IndexedComponent, &gSim.Indexed, 0 );
			CONST SubgroupData* subdata0			= ListPtr( SubgroupData, &vars.SubgroupsInternal, 0 );

			SimulatedComponent* coi;
			FLOAT initMixtureWeight, initMixtureMols;
			FLOAT P, lnP;
			UINT coiIndex;

			initMixtureWeight = 0.f;
			initMixtureMols = 0.f;
			coi = NULL;
			P	= vars.LocalPressure;
			lnP = ln( P );		// always compute, needed for RunSimulation
			coiIndex = UINT_MAX;

			for( i=0; i<count; ++i ) {
				simulated = ListPtr( SimulatedComponent, &vars.Simulated, i );
				indexed = simulated->data;

				FLOAT imols = simulated->mols / fSumMoles;

				simulated->bulk_x_i	= imols;
				simulated->mols = imols;				// we simulate distillation of 1 mol
				simulated->backupMols = imols;

				initMixtureWeight = initMixtureWeight + imols * indexed->MW;
				initMixtureMols = initMixtureMols + imols;

				// calculate mixture parts (optimisation)
				UINT j, jcount;
				FilePart* file;
				List* file_parts;

				file_parts = &indexed->file_parts;
				jcount = ListSize( file_parts );

				// record which subgroups are being used (don't bother checking if UNIFAC is being used)
				for( j=0; j<jcount; ++j ) {
					file = ListPtr( FilePart, file_parts, j );
					vars.UNIFAC.MixLinearParts[ file->data - subdata0 ].v_k += file->v_k;
				}

				// update pure BP cache, since it's needed for initial guesses
				UNIFAC_CacheComponentBP( indexed, indexed->simt_bp, P, &lnP, InDegK );

				UINT coiMapIndex = indexed - indexeddata0;
				if( coiMapIndex == vars.LocalCOI ) {
					Assert( !coi );
					coi = simulated;
				}

				// kind of confusing - UI uses the index in the static data list because the simulated list hasn't been built yet
				coiIndex = i;

			#if UNIFAC_TEST
				// enforce correct mol fracs for liq phase activity verification
				if( !wcscmp( indexed->name.str, L"C7 (heptane)" ) ) 
					simulated->bulk_x_i = simulated->mols = simulated->backupMols = 0.6f;
				else if( !wcscmp( indexed->name.str, L"Diethylamine" ) )
					simulated->bulk_x_i = simulated->mols = simulated->backupMols = 0.4f;
				else simulated->bulk_x_i = simulated->mols = simulated->backupMols = 0.f;
			#endif
			}

			// some UNIFAC code will run, must setup memory
			if( ( vars.LocalCompute & ( COMPUTE_UNIFAC_SIMULATION | COMPUTE_UNIFAC_VLE ) ) &&	
				( ( vars.SimulationComputed & ( COMPUTE_UNIFAC_SIMULATION | COMPUTE_UNIFAC_VLE ) ) != ( vars.LocalCompute & ( COMPUTE_UNIFAC_SIMULATION | COMPUTE_UNIFAC_VLE ) ) ) ) 
			{
				UNIFAC_PartitionMemory( );
			}
		#if _DEBUG
			else {
				vars.L0.bik_0 = NULL;		// make sure we crash
			}
		#endif

			// test against reference material
		#if UNIFAC_TEST
			if( ( vars.LocalCompute & ( COMPUTE_UNIFAC_SIMULATION | COMPUTE_UNIFAC_VLE ) ) &&	
				( ( vars.SimulationComputed & ( COMPUTE_UNIFAC_SIMULATION | COMPUTE_UNIFAC_VLE ) ) != ( vars.LocalCompute & ( COMPUTE_UNIFAC_SIMULATION | COMPUTE_UNIFAC_VLE ) ) ) ) 
			{
				// copy into phase
				for( i=0; i<count; ++i ) {
					simulated	= ListPtr( SimulatedComponent, &vars.Simulated, i );
					vars.L0.phase_x_i[ i ] = simulated->bulk_x_i;
				}

				UNIFAC_CompositionDependent( &vars.L0 );
				UNIFAC_TemperatureDependent( &vars.L0, 308.15f, FALSE );

				Assert( count==2 );
				for( i=0; i<count; ++i ) {
					simulated = ListPtr( SimulatedComponent, &vars.Simulated, i );
					indexed	  = simulated->data;

					FLOAT activity	= LiquidPhaseActivityCoeff( &vars.L0, i, simulated, 308.15f, FALSE );
					if( !wcscmp( indexed->name.str, L"C7 (heptane)" ) ) {
						Assert( fabsf( activity - 1.047f ) < 0.001f );
					}
					else if( !wcscmp( indexed->name.str, L"Diethylamine" ) ) {
						Assert( fabsf( activity - 1.133f ) < 0.001f );
					}
					else {
						Assert( FALSE );
					}
				}
			}
		#endif

			if( needsClearDistillation && !ListSize( &gUI.Distillation.lines ) )
				needsClearDistillation = FALSE;
			if( needsClearVLE && !ListSize( &gUI.VLE.lines ) )
				needsClearVLE = FALSE;

			ComputeVLE( coi, coiIndex, initMixtureWeight, initMixtureMols, P, lnP, &needsClearVLE );
			RunSimulation( coi, coiIndex, initMixtureWeight, initMixtureMols, P, lnP, &needsClearDistillation );

			vars.SimulationComputed = ( RequestedComputation ) ( vars.LocalCompute | vars.SimulationComputed );
		}

		//
		// flush out any computations
		//

		count = ListSize( &vars.VLELinesPending );
		if( (count > 0) || needsClearVLE ) {
			AcquireSRWLockExclusive( &gUI.VLE.lock );

			for( i=0; i<count; ++i ) {
				FlushGraphLine( &gUI.VLE, *ListPtr( GraphLine*, &vars.VLELinesPending, i ) );
			}
			OnAcquireGraphLock( &gUI.VLE, &needsClearVLE );

			ReleaseSRWLockExclusive( &gUI.VLE.lock );
			ListClearMaintainAlloc( &vars.VLELinesPending, LIST_PRIORITY_BACK );
		}

		count = ListSize( &vars.DistillationLinesPending );
		if( (count > 0) || needsClearDistillation ) {
			AcquireSRWLockExclusive( &gUI.Distillation.lock );

			for( i=0; i<count; ++i ) {
				FlushGraphLine( &gUI.Distillation, *ListPtr( GraphLine*, &vars.DistillationLinesPending, i ) );
			}
			OnAcquireGraphLock( &gUI.Distillation, &needsClearDistillation );

			ReleaseSRWLockExclusive( &gUI.Distillation.lock );
			ListClearMaintainAlloc( &vars.DistillationLinesPending, LIST_PRIORITY_BACK );
		}

		UI_QueuePaint( );
	}

	return 0;
}

/// globals
VOID UNIFAC_Entry( ) {
	ListConstruct( &gSim.Indexed, sizeof( IndexedComponent ) );
	ListConstruct( &vars.Simulated, sizeof( SimulatedComponent ) );
	ListConstruct( &vars.SubgroupsInternal, sizeof( SubgroupData ) );
	ListConstruct( &vars.SubgroupsName, sizeof( RenderName ) );
	ListConstruct( &vars.GraphLines, sizeof( GraphLine ) );
	ListConstruct( &vars.DistillationLinesPending, sizeof( GraphLine* ) );
	ListConstruct( &vars.VLELinesPending, sizeof( GraphLine* ) );
	HashMapConstruct( &vars.SubgroupsLookup );
	vars.Maingroups = NULL;
	vars.BPMemory = NULL;

	ListConstruct( &vars.UNIFAC.MixCompressedParts, sizeof( ComponentPart ) );
	ListConstruct( &vars.UNIFAC.bytes, sizeof( BYTE ) );
	vars.UNIFAC.LinearToCompressed = NULL;
	vars.UNIFAC.MixLinearParts = NULL;
	vars.UNIFAC.numMissing = 0;

	gSim.ReqSimulation		= 0;
	gSim.ReqSimP				= 100.f;
	gSim.ReqCOI				= -1;
	gSim.ReqPlates			= 1;
	gSim.ReqCompute			= COMPUTE_NONE;
	gSim.ReqBalanceComponent	= -1;
	vars.ErrorBuffer[ 0 ]	= TEXT( '\0' );

	gSim.hSimulationEvent	= NULL;
	gSim.hSimulationThread	= NULL;

	vars.LocalSimulation	= gSim.ReqSimulation;
	vars.LocalPressure		= gSim.ReqSimP;
	vars.LocalCOI			= gSim.ReqCOI;
	vars.LocalPlates			= gSim.ReqPlates;
	vars.LocalCompute		= gSim.ReqCompute;

	vars.MainGroup_MaxIndexable = 0;
	vars.SubGroup_MaxIndexable = 0;
	vars.SimulationComputed = COMPUTE_NONE;

	// ReqSimulationLock
}

BOOL UNIFAC_Create( ) {
	gMain.pErrorMsg = TEXT( "UNIFAC error" );
	InitializeSRWLock( &gSim.ReqSimulationLock );

	gSim.hSimulationEvent = CreateEvent( NULL, FALSE, FALSE, NULL );
	if( gSim.hSimulationEvent == NULL )
		return FALSE;

	// set aside memory for lines
	{
		UINT count;
		GraphLine tmp;

		ListConstruct( &tmp.points, sizeof( PointF ) );
		tmp.inUse = FALSE;
		tmp.simCounter = UINT_MAX;

		CONST BOOL normalYAxis = FALSE;
		CONST BOOL altYAxis = TRUE;

		count = NUM_THERMO_MODELS * LINE_COMPLEMENT;
		ListReserve( &vars.GraphLines, count, LIST_PRIORITY_BACK, FALSE );
		AllocGraphEntries( IDEAL_SIM_T,				&tmp, normalYAxis );	AllocGraphEntries( UNIFAC_SIM_T,			&tmp, normalYAxis );
		AllocGraphEntries( IDEAL_SIM_COI_XWT,		&tmp, altYAxis );		AllocGraphEntries( UNIFAC_SIM_COI_XWT,		&tmp, altYAxis );
		AllocGraphEntries( IDEAL_SIM_COI_YWT,		&tmp, altYAxis );		AllocGraphEntries( UNIFAC_SIM_COI_YWT,		&tmp, altYAxis );
		AllocGraphEntries( IDEAL_SIM_COI_RECOVERY,	&tmp, altYAxis );		AllocGraphEntries( UNIFAC_SIM_COI_RECOVERY, &tmp, altYAxis );
		AllocGraphEntries( IDEAL_SIM_COI_DSTLWT,	&tmp, altYAxis );		AllocGraphEntries( UNIFAC_SIM_COI_DSTLWT,	&tmp, altYAxis );

		AllocGraphEntries( IDEAL_VLE_T_Xa,			&tmp, normalYAxis );	AllocGraphEntries( IDEAL_VLE_T_Xb,			&tmp, normalYAxis );	
		AllocGraphEntries( UNIFAC_VLE_T_Xa,			&tmp, normalYAxis );	AllocGraphEntries( UNIFAC_VLE_T_Xb,			&tmp, normalYAxis );
		
		AllocGraphEntries( IDEAL_VLE_T_Ya,			&tmp, normalYAxis );	AllocGraphEntries( IDEAL_VLE_T_Yb,			&tmp, normalYAxis );
		AllocGraphEntries( UNIFAC_VLE_T_Ya,			&tmp, normalYAxis );	AllocGraphEntries( UNIFAC_VLE_T_Yb,			&tmp, normalYAxis );
	
		if( vars.GraphLines.size != count )
			return FALSE;
	}

	gMain.pErrorMsg = TEXT( "Error reading " FILE_SUB_GROUPS );
	if( !ReadSubGroups( ) )
		return FALSE;

	gMain.pErrorMsg = TEXT( "Error reading " FILE_MAIN_GROUPS );
	if( !ReadMainGroups( ) )
		return FALSE;

	gMain.pErrorMsg = TEXT( "Error reading " FILE_COMPONENTS );
	if( !ReadComponents( ) )
		return FALSE;

	gMain.pErrorMsg = NULL;
	return TRUE;
}

VOID UNIFAC_Shutdown( ) {

	UINT i, count;

	if( vars.Maingroups ) {
		INT maxMainGroup = GetMaxIndexableMainGroup( );
		memfree( ( maxMainGroup+1 ) * ( maxMainGroup+1 ) * sizeof( NumberToken ), vars.Maingroups );
	}

	if( vars.UNIFAC.LinearToCompressed ) {
		INT maxSubGroup = GetMaxIndexableSubGroup( );
		memfree( ( maxSubGroup+1 ) * ( sizeof( UINT )*2 + sizeof( ComponentPart ) ), vars.UNIFAC.LinearToCompressed );
	}
	// 	UNIFAC.MixLinearParts is merged with this alloc

	if( vars.BPMemory ) {
		count = ListSize( &gSim.Indexed );
		memfree( sizeof( CachedBP )*count*2 + 64, vars.BPMemory );
	}

	count = ListSize( &gSim.Indexed );
	for( i=0; i<count; ++i ) {
		IndexedComponent* indexed = ListPtr( IndexedComponent, &gSim.Indexed, i );
		ListDeallocate( &indexed->file_parts );
		memfree( indexed->name.allocSize, indexed->name.str );
	}

	count = ListSize( &vars.SubgroupsName );
	for( i=0; i<count; ++i ) {
		RenderName* name = ListPtr( RenderName, &vars.SubgroupsName, i );
		memfree( name->allocSize, name->str );
	}

	count = ListSize( &vars.GraphLines );
	for( i=0; i<count; ++i ) {
		GraphLine* line = ListPtr( GraphLine, &vars.GraphLines, i );
		ListDeallocate( &line->points );
	}

	ListDeallocate( &gSim.Indexed );
	ListDeallocate( &vars.Simulated );
	ListDeallocate( &vars.SubgroupsInternal );
	ListDeallocate( &vars.SubgroupsName );
	ListDeallocate( &vars.GraphLines );
	ListDeallocate( &vars.DistillationLinesPending );
	ListDeallocate( &vars.VLELinesPending );
	HashMapDeallocate( &vars.SubgroupsLookup );

	ListDeallocate( &vars.UNIFAC.MixCompressedParts );
	ListDeallocate( &vars.UNIFAC.bytes );
	
	if( gSim.hSimulationEvent != NULL )
		CloseHandle( gSim.hSimulationEvent );
	if( gSim.hSimulationThread != NULL ) {
		Assert( FALSE );
		CloseHandle( gSim.hSimulationThread );
	}
	
	// shouldn't do anything, but just to be safe
	gSim.ReqSimulation = SIMULATION_PENDING_SHUTDOWN;
}

BOOL UNIFAC_LaunchSimulationThread( ) {

#if UNIFAC_TEST
	UINT i,count;
	IndexedComponent* indexed;

	count = ListSize( &gSim.Indexed );

	for( i=0; i<count; ++i ) {
		indexed = ListPtr( IndexedComponent, &gSim.Indexed, i );

		// the simulation code forces the correct mol fracs for the test case
		if( !wcscmp( indexed->name.str, L"C7 (heptane)" ) ) 
			indexed->input_weight = 50.f;
		else if( !wcscmp( indexed->name.str, L"Diethylamine" ) )
			indexed->input_weight = 50.f;
	}

	UNIFAC_UpdateReqCOILocked( -1 );
	gSim.ReqCompute = ( RequestedComputation ) ( COMPUTE_ALL );
	++gSim.ReqSimulation;

	if( gSim.hSimulationEvent )
		SetEvent( gSim.hSimulationEvent );
#endif

	gSim.hSimulationThread = CreateThread( NULL, 0, SimulationThread, NULL, 0, NULL );
	return gSim.hSimulationThread != NULL;
}

VOID UNIFAC_CacheComponentBP( IndexedComponent* i, CachedBP* bp, FLOAT P, FLOAT* lnP, BOOL degC ) {
	if( bp->P == P )
		return;

	if( *lnP == LnPNotComputed )
		*lnP = ln( P );

	FLOAT pureBp = PureComponentBP( i, P, *lnP );
	bp->polarity = pureBp / i->MW;

	if( degC )
		pureBp -= 273.15f;

	bp->P = P;
	bp->bpDegC_Or_K = pureBp;
}

VOID UNIFAC_UpdateReqCOILocked( INT rawSelectedCOI ) {
	if( rawSelectedCOI != -1 ) {
		gSim.ReqCOI = rawSelectedCOI;
		return;
	}

	// with no selection, default to MVC
	FLOAT P, lnP;
	P	= gSim.ReqSimP;
	lnP = LnPNotComputed;

	gSim.ReqCOI = -1;
	FLOAT minBP = FLT_MAX;

	UINT i,count;
	count = ListSize( &gSim.Indexed );

	// this may seem bad to do in here, but the UNIFAC thread will
	// have to do this computation anyway so hanging is not a problem

	for( i=0; i<count; ++i ) {
		IndexedComponent* indexed = ListPtr( IndexedComponent, &gSim.Indexed, i );

		if( i==gSim.ReqBalanceComponent || indexed->input_weight>0 ) {
			CachedBP* cbp = indexed->uit_bp;
			UNIFAC_CacheComponentBP( indexed, cbp, P, &lnP, InDegC );

			// 
			if( minBP > cbp->bpDegC_Or_K ) {
				minBP = cbp->bpDegC_Or_K;
				gSim.ReqCOI = i;
			}
		}
	}
}

VOID UNIFAC_CanUseVLLEOptions( BOOL* poutHasOrganics, BOOL* poutHasWater ) {
	
	BOOL hasOrganics, hasWater;
	hasOrganics = FALSE;
	hasWater = FALSE;
	
	UINT i,count;
	count = ListSize( &gSim.Indexed );

	for( i=0; i<count; ++i ) {
		IndexedComponent* indexed = ListPtr( IndexedComponent, &gSim.Indexed, i );

		if( i==gSim.ReqBalanceComponent || indexed->input_weight>0 ) {
			if( IS_COMPONENT_WATER( indexed ) ) 
				hasWater = TRUE;
			else hasOrganics = TRUE;
			
			if( hasWater && hasOrganics )
				break;
		}
	}

	*poutHasOrganics = hasOrganics;
	*poutHasWater = hasWater;
}