#include "unifac.h"
#include "ui.h"

#include <gdiplus.h>
using namespace Gdiplus;		// for PointF

#ifdef SUPPRESS_WARNINGS
#pragma warning( disable : 4244 )		// '=': conversion from 'double' to 'FLOAT', possible loss of data
#pragma warning( disable : 4389 )		// '==': signed/unsigned mismatch
#pragma warning( disable : 4018 )		// '<': signed/unsigned mismatch
#pragma warning( disable : 4312 )		// 'type cast': conversion from 'UINT' to 'LinearSubgroupData *' of greater size
#pragma warning( disable : 4701 )		// potentially uninitialized local variable 'multiple' used
#endif

#ifdef USE_ASSERT
//#define UNIFAC_TEST		// enforce test case?
#endif

// #define UseBisectionAccel

/// globals
SRWLOCK ReqSimulationLock;
UINT	ReqSimulation;
FLOAT	ReqSimP;
INT		ReqCOI;
UINT	ReqPlates;
RequestedComputation ReqCompute;

List	Indexed;		// IndexedComponent
INT		BalanceComponent;

HANDLE hSimulationEvent;
HANDLE hSimulationThread;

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

typedef struct {			// NOTE: temperature dependent tables have two values (numerical derivative)
	FLOAT J_denom, L_denom;
	FLOAT* eki, *thetak, *tmk_0, *tmk_1, *bik_0, *bik_1, *sk_0, *sk_1;		// tables
	SimulatedPart* memSimParts;					// not read directly, see UNIFAC_PartitionMemory
	MissingInteraction missing[ MAX_MISSING_INTERACTIONS ];
	UINT numMissing;

	FLOAT prevBPDeviation;						// deviation from the simple guess
	FLOAT initialVLEDeviation, initialSimulationDeviation;

	//
	// components are converted from file space (file_parts) to linear space (MixLinearParts),
	// and then a compressed list (MixCompressedParts) is built and that's what is used for the simulator (eki, tmk, etc)
	//

	UINT*			LinearToCompressed;		// to go from linear part to index used for eki, tmk, etc
	ComponentPart*	MixLinearParts;			// sum of v_k for all components in a mixture
	List			MixCompressedParts;		// ComponentPart; as above
	List			bytes;					// BYTE; raw memory that is assigned to eki, tmk, etc + simulated->compressed_parts
} ActivityCache;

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
static VOID UNIFAC_CompositionDependent( );
static VOID UNIFAC_TemperatureDependent( FLOAT T, BOOL useAltTemp );
static FLOAT PureComponentBP( IndexedComponent* i, FLOAT P, FLOAT lnP );
static FLOAT IdealSolutionBP( FLOAT P, FLOAT lnP );
static FLOAT UNIFACSolutionBP( FLOAT P, FLOAT lnP );
static VOID NormalizeVapourComposition( );

// shared/for handling visualisation
static VOID AllocGraphEntries( LineID id, GraphLine* tmp, BOOL altYAxis );
static GraphLine* GetGraphLine( LineID id );
static VOID RecordToGraphLine( GraphLine* gl, PointF* point );
static VOID FlushGraphLine( GraphPaper* paper, GraphLine* gl );
static VOID OnAcquireGraphLock( GraphPaper* paper, BOOL* needsClear );

// VLE
static VOID ComputeVLE( SimulatedComponent* coi, FLOAT initialWeight, FLOAT initialMols, FLOAT P, FLOAT lnP, BOOL* needsClearVLE );

// simulation
static VOID RecordData( DataRecorder* dr, FLOAT bpInK, FLOAT mixtureWeight, FLOAT mixtureMols, FLOAT vapourStepWeight );
static VOID RunSimulation( SimulatedComponent* coi, FLOAT initialWeight, FLOAT initialMols, FLOAT P, FLOAT lnP, BOOL* needsClearDistillation );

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

static HashMap		SubgroupsLookup;	// SubgroupData*; each value is a ptr to SubgroupData. only used during initialisation
static List			SubgroupsInternal;	// SubgroupData;  big list of all subgroups
static NumberToken*	Maingroups;		// a_ij
static CachedBP*	BPMemory;			// 

static RequestedComputation SimulationComputed;		// for this simulation (ReqSimulation/LocalSimulation counter), what have we already computed...
static List			Simulated;						// SimulatedComponent
static ActivityCache UNIFAC;

static List		GraphLines;						// GraphLine; 
static List		DistillationLinesPending;		// GraphLine*; lines waiting to be added/replaced in Distillation graph
static List		VLELinesPending;				// GraphLine*;

static TCHAR	ErrorBuffer[ 256 ];
static INT		MainGroup_MaxIndexable;
static INT		SubGroup_MaxIndexable;

static UINT		LocalSimulation;
static FLOAT	LocalPressure;
static INT		LocalCOI;
static UINT		LocalPlates;
static RequestedComputation	LocalCompute;		// ... vs what did the user ask to compute?

static INT GetMaxIndexableMainGroup( ) {
	Assert( ListSize( &SubgroupsInternal ) > 0 );
	SubgroupData* maxSubData;
	maxSubData = ListPtr( SubgroupData, &SubgroupsInternal, ListSize( &SubgroupsInternal )-1 );
	
	return maxSubData->mainGroup;
}

static INT GetMaxIndexableSubGroup( ) {
	Assert( ListSize( &SubgroupsInternal ) > 0 );
	return ListSize( &SubgroupsInternal ) - 1;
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

	if( fopen_s( &file, FILE_SUB_GROUPS, "r" ) )
		return FALSE;
	lineCount	= 0;
	index		= 0;
	resultOkay	= FALSE;
	inMainGroup	= FALSE;

	HashMapReserve( &SubgroupsLookup, NULL, 64, TRUE );

	while( TRUE ) {
		
		result = GetNextToken( file, &lineCount, buffer, ARRAYSIZE( buffer ), NULL, ReadAsString, ByWhitespace );
		if( result == TokenEOF ) {
			resultOkay = ( ListSize( &SubgroupsInternal ) > 0 );
			break;
		}
		if( result != TokenOkay )
			continue;

		// end of main group, advance index
		if( !strcmp( buffer, "}" ) ) {
			if( !inMainGroup ) {
				_stprintf_s( ErrorBuffer, ARRAYSIZE( ErrorBuffer ), TEXT( FILE_SUB_GROUPS " error near line %d. Missing opening {" ), lineCount );
				pErrorMsg = ErrorBuffer;
				break;
			}
			inMainGroup = FALSE;
			index = index + 1;
			continue;
		}

		// start of new main group, but not much to do except error check
		if( !strcmp( buffer, "{" ) ) {
			if( inMainGroup ) {
				_stprintf_s( ErrorBuffer, ARRAYSIZE( ErrorBuffer ), TEXT( FILE_SUB_GROUPS " error near line %d. Missing closing }" ), lineCount );
				pErrorMsg = ErrorBuffer;
				break;
			}
			inMainGroup = TRUE;
			continue;
		}

		// trying to set index, be careful
		if( !strcmp( buffer, "i" ) ) {

			result = GetNextToken( file, &lineCount, buffer, ARRAYSIZE( buffer ), &num1, ReadAsInteger, ByQuotes );
			if( ( result != TokenOkay ) || ( num1.ival < index ) || ( num1.ival >= 128 ) ) {
				_stprintf_s( ErrorBuffer, ARRAYSIZE( ErrorBuffer ), TEXT( FILE_SUB_GROUPS " error near line %d when attempting to read index" ), lineCount );
				pErrorMsg = ErrorBuffer;
				break;
			}

			index = num1.ival;
			continue;
		}

		// down here, it's a sub group label like CH3
		hash = GetHash( buffer );		// get hash before buffer gets overwritten

		// fetch relative volume and surface area contributions, but only if we're in a main group
		if( !inMainGroup || 
			( GetNextToken( file, &lineCount, buffer, ARRAYSIZE( buffer ), &num1, ReadAsFloat, ByQuotes ) != TokenOkay ) ||
			( GetNextToken( file, &lineCount, buffer, ARRAYSIZE( buffer ), &num2, ReadAsFloat, ByQuotes ) != TokenOkay ) )
		{
			_stprintf_s( ErrorBuffer, ARRAYSIZE( ErrorBuffer ), TEXT( FILE_SUB_GROUPS " error near line %d when attempting to read group contributions" ), lineCount );
			pErrorMsg = ErrorBuffer;
			break;
		}

		hashMapOkay = HashMapAdd( &SubgroupsLookup, hash, ListSize( &SubgroupsInternal ), HashMap_CollisionIsFail );

		if( !hashMapOkay ) {
			_stprintf_s( ErrorBuffer, ARRAYSIZE( ErrorBuffer ), TEXT( FILE_SUB_GROUPS " error near line %d. Hash collision" ), lineCount );
			pErrorMsg = ErrorBuffer;
			break;
		}

		subgroup.mainGroup = index;
		subgroup.R_k = num1.fval;
		subgroup.Q_k = num2.fval;

		ListPushBack( &SubgroupsInternal, 16, LIST_PRIORITY_BACK, &subgroup );
	}

	if( resultOkay ) {
		// now that the pointers won't change, remap hash entries to point to the subgroup data
		UINT i, numbuckets;
		HashEntry* block, *entry;

		numbuckets = SubgroupsLookup.numbuckets;
		block = SubgroupsLookup.block;

		ShrinkToFit( &SubgroupsInternal, LIST_PRIORITY_BACK );

		for( i=0; i<numbuckets; ++i ) {
			entry = block + i;

			while( TRUE ) {
				if( entry->hash != HASH_INVALID ) {
					entry->value = ( INT_PTR ) ListPtrRaw( &SubgroupsInternal, entry->value );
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

		BYTE* memory = ( BYTE* ) memalloc( allocLinearToCompressed + allocMixLinearParts );

		UNIFAC.LinearToCompressed = ( UINT* ) ( memory+0 );
		UNIFAC.MixLinearParts = ( ComponentPart* ) ( memory+allocLinearToCompressed );		//may aswell merge the alloc

		for( i=0; i<scount+1; ++i ) {
			mixturePart = UNIFAC.MixLinearParts + i;
			mixturePart->data = *ListPtr( SubgroupData, &SubgroupsInternal, i );			// make a copy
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
	MainGroup_MaxIndexable = maxMainGroup;
	SubGroup_MaxIndexable  = maxSubGroup;
	
	Maingroups = ( NumberToken* ) memalloc( numFloats * sizeof( NumberToken ) );
	for( UINT i = 0; i < numFloats; ++i ) {
		// assume ideal interaction when interaction is not present, but make sure it's flagged by -0.f
		Maingroups[ i ].ival = InteractionInvalidValue;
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
			_stprintf_s( ErrorBuffer, ARRAYSIZE( ErrorBuffer ), TEXT( FILE_MAIN_GROUPS " error near line %d. Lost track" ), lineCount );
			pErrorMsg = ErrorBuffer;
			break;
		}

		if( num1.ival < 0 || num2.ival < 0 || num1.ival > maxMainGroup || num2.ival > maxMainGroup ) {
			_stprintf_s( ErrorBuffer, ARRAYSIZE( ErrorBuffer ), TEXT( FILE_MAIN_GROUPS " error near line %d. Out of range interaction" ), lineCount );
			pErrorMsg = ErrorBuffer;
			break;
		}

		// don't let a typed -0.0 make this think a value is missing
		if( !IsInteractionPresent( num3 ) ) {
			num3.fval = 0.f;
		}

		Maingroups[ num1.ival * ( maxMainGroup+1 ) + num2.ival ].fval = num3.fval;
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
	component.bytes_name = 0;
	component.hasExt = FALSE;
	component.name = NULL;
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
			resultOkay = ( ListSize( &Indexed ) > 0 );
			break;
		}
		if( result != TokenOkay )
			continue;

		hash = GetHash( buffer );

		// make sure file is okay
		if( hash == CloseBrace ) {
			if( !inComponent ) {
				_stprintf_s( ErrorBuffer, ARRAYSIZE( ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d. Missing opening {" ), lineCount );
				pErrorMsg = ErrorBuffer;
				break;
			}
			inComponent = FALSE;

			// end of component, check it's okay and add to list
			if( ( ListSize( &component.file_parts ) <= 0 ) || ( component.name == NULL ) ) {
				_stprintf_s( ErrorBuffer, ARRAYSIZE( ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d. Missing key component properties" ), lineCount );
				pErrorMsg = ErrorBuffer;
				break;
			}

			if( component.D_x_lnT != 0.f || component.E_x_TF != 0.f || component.G_x_TH != 0.f ) {
				component.hasExt = TRUE;

				if( unit_temperature != TUNIT_K ) {
					_stprintf_s( ErrorBuffer, ARRAYSIZE( ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d. Extensions require units of K" ), lineCount );
					pErrorMsg = ErrorBuffer;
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

			ListPushBack( &Indexed, 16, LIST_PRIORITY_BACK, &component );
			ListConstruct( &component.file_parts, sizeof( FilePart ) );		// hand off memory
			component.name = NULL;
			component.hasExt = FALSE;
			component.bytes_name = 0;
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
				_stprintf_s( ErrorBuffer, ARRAYSIZE( ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d. Missing closing }" ), lineCount );
				pErrorMsg = ErrorBuffer;
				break;
			}
			inComponent = TRUE;
			continue;
		}

		// down here, we're trying to process component fields
		//
		if( !inComponent ) {
			_stprintf_s( ErrorBuffer, ARRAYSIZE( ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d. Unexpected token outside of component braces {}" ), lineCount );
			pErrorMsg = ErrorBuffer;
			break;
		}

		if( hash == name ) {
			if( component.name || ( GetNextToken( file, &lineCount, buffer, ARRAYSIZE( buffer ), NULL, ReadAsString, ByQuotes ) != TokenOkay ) ) {
				_stprintf_s( ErrorBuffer, ARRAYSIZE( ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d when trying to read property by 'name'" ), lineCount );
				pErrorMsg = ErrorBuffer;
				break;
			}

			// GDI uses WCHAR, so have to convert
			INT len = MultiByteToWideChar( CP_UTF8, 0, buffer, -1, NULL, 0 );

			component.bytes_name = sizeof( WCHAR ) * len;
			component.name		 = ( WCHAR* ) memalloc( component.bytes_name );

			MultiByteToWideChar( CP_UTF8, 0, buffer, -1, component.name, len );
			continue;
		}

		// simple float properties, no duplicate checking
		if( hash == MW || hash == A || hash == B || hash == C ) {
			if( GetNextToken( file, &lineCount, buffer, ARRAYSIZE( buffer ), &num, ReadAsFloat, ByQuotes ) != TokenOkay ) {
				_stprintf_s( ErrorBuffer, ARRAYSIZE( ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d when trying to read property by 'MW'" ), lineCount );
				pErrorMsg = ErrorBuffer;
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
				_stprintf_s( ErrorBuffer, ARRAYSIZE( ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d when trying to read property by 'vap'" ), lineCount );
				pErrorMsg = ErrorBuffer;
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
				_stprintf_s( ErrorBuffer, ARRAYSIZE( ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d when trying to read property by 'ext'" ), lineCount );
				pErrorMsg = ErrorBuffer;
				break;
			}

			hash = GetHash( buffer );

			// logarithmic extension term
			if( hash == ext_ln_t || hash == ext_log10_t ) {

				if( component.D_x_lnT != 0.f ) {
					_stprintf_s( ErrorBuffer, ARRAYSIZE( ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d. Too many extensions" ), lineCount );
					pErrorMsg = ErrorBuffer;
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
					_stprintf_s( ErrorBuffer, ARRAYSIZE( ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d. Too many extensions" ), lineCount );
					pErrorMsg = ErrorBuffer;
					break;
				}

				continue;
			}

			_stprintf_s( ErrorBuffer, ARRAYSIZE( ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d when trying to read property by 'ext'" ), lineCount );
			pErrorMsg = ErrorBuffer;
			break;
		}

		// has to be a subgroup part
		{
			HashEntry* entry  = HashMapFind( &SubgroupsLookup, hash );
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
		_stprintf_s( ErrorBuffer, ARRAYSIZE( ErrorBuffer ), TEXT( FILE_COMPONENTS " error near line %d" ), lineCount );
		pErrorMsg = ErrorBuffer;
		break;
	}

	// read okay, allocate memory for cached b.p.
	if( resultOkay ) {
		UINT i, count, allocSize;
		IndexedComponent* indexed;
		count = ListSize( &Indexed );

		allocSize	= sizeof( CachedBP )*count*2 + 64;
		BPMemory	= ( CachedBP* ) memalloc( allocSize );
		memset( BPMemory, 0, allocSize );

		CachedBP* uit = BPMemory;
		CachedBP* simt = ( CachedBP* )( ((UINT_PTR) uit) + sizeof( CachedBP )*count + 64 );		// start at the end of the ui memory + cache line

		for( i=0; i<count; ++i ) {
			indexed = ListPtr( IndexedComponent, &Indexed, i );
			indexed->uit_bp		= uit + i;
			indexed->simt_bp	= simt + i;
		}
	}

	// we should not have any lingering parts with result okay
	Assert( !resultOkay || ( component.file_parts.memory == NULL ) );
	Assert( !resultOkay || ( component.name == NULL ) );

	ListDeallocate( &component.file_parts );
	memfree( component.bytes_name, component.name );
	
	// deallocate SubgroupsLookup now we're done with it
	HashMapDeallocate( &SubgroupsLookup );
	ShrinkToFit( &Indexed, LIST_PRIORITY_BACK );

	fclose( file );
	return resultOkay;
}

static VOID UNIFAC_PartitionMemory( ) {

	UINT i, simcount, subgroups;
	SimulatedComponent* simulated;
	IndexedComponent* indexed;

	ListClearMaintainAlloc( &UNIFAC.MixCompressedParts, LIST_PRIORITY_BACK );

	// build the compressed parts
	for( i=0; i<SubGroup_MaxIndexable+1; ++i ) {
		ComponentPart* mixture = UNIFAC.MixLinearParts + i;
		if( mixture->v_k > 0 ) {
			UNIFAC.LinearToCompressed[ i ] = ListSize( &UNIFAC.MixCompressedParts );
			ListPushBack( &UNIFAC.MixCompressedParts, 8, LIST_PRIORITY_BACK, mixture );
		}
	}

	simcount = ListSize( &Simulated );
	subgroups = ListSize( &UNIFAC.MixCompressedParts );

	// partition memory
	{
		ListClearMaintainAlloc( &UNIFAC.bytes, LIST_PRIORITY_BACK );

		UINT eki = sizeof( FLOAT) * ( simcount * subgroups );
		UINT thetak = sizeof( FLOAT ) * ( subgroups );
		UINT tmk = sizeof( FLOAT) * ( subgroups * subgroups );
		UINT bik = sizeof( FLOAT) * ( subgroups * simcount );
		UINT sk	 = sizeof( FLOAT ) * ( subgroups );
		UINT simPartsMem = sizeof( SimulatedPart ) * ( simcount * subgroups );

		UINT sum = eki + thetak + tmk*2 + bik*2 + sk*2 + simPartsMem;		// *2 for temperature dependant

		ListReserve( &UNIFAC.bytes, sum, LIST_PRIORITY_BACK, FALSE );
		UNIFAC.bytes.size = sum;

		UINT ptr = 0;

		UNIFAC.eki = ( FLOAT* )( ListPtr( BYTE, &UNIFAC.bytes, ptr ) );	ptr += eki;
		UNIFAC.thetak = ( FLOAT* )( ListPtr( BYTE, &UNIFAC.bytes, ptr ) ); ptr += thetak;
		UNIFAC.tmk_0 = ( FLOAT* )( ListPtr( BYTE, &UNIFAC.bytes, ptr ) ); ptr += tmk;
		UNIFAC.tmk_1 = ( FLOAT* )( ListPtr( BYTE, &UNIFAC.bytes, ptr ) ); ptr += tmk;
		UNIFAC.bik_0 = ( FLOAT* )( ListPtr( BYTE, &UNIFAC.bytes, ptr ) ); ptr += bik;
		UNIFAC.bik_1 = ( FLOAT* )( ListPtr( BYTE, &UNIFAC.bytes, ptr ) ); ptr += bik;
		UNIFAC.sk_0 = ( FLOAT* )( ListPtr( BYTE, &UNIFAC.bytes, ptr ) ); ptr += sk;
		UNIFAC.sk_1 = ( FLOAT* )( ListPtr( BYTE, &UNIFAC.bytes, ptr ) ); ptr += sk;
		UNIFAC.memSimParts = ( SimulatedPart* )( ListPtr( BYTE, &UNIFAC.bytes, ptr ) ); ptr += simPartsMem;

		Assert( ptr==sum );
	}

	// assign to components
	{
		UINT j, fileCount;
		List* fileList;

		memset( UNIFAC.memSimParts, 0, simcount * subgroups * sizeof( SimulatedPart ) );
		CONST SubgroupData* subdata0			= ListPtr( SubgroupData, &SubgroupsInternal, 0 );

		for( i=0; i<simcount; ++i ) {
			simulated = ListPtr( SimulatedComponent, &Simulated, i );
			indexed = simulated->data;

			fileList = &indexed->file_parts;
			fileCount = ListSize( fileList );

			SimulatedPart* simparts = UNIFAC.memSimParts + i * subgroups;

			for( j=0; j<fileCount; ++j ) {
				FilePart* part			= ListPtr( FilePart, fileList, j );
				UINT linearIndex		= part->data - subdata0;
				UINT compressedIndex	= UNIFAC.LinearToCompressed[ linearIndex ];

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
		
		UNIFAC.numMissing	= 0;
		maxMainGroup		= GetMaxIndexableMainGroup( );

		for( m=0; m<subgroups; ++m ) {
			INT mpart = ListPtr( ComponentPart, &UNIFAC.MixCompressedParts, m )->data.mainGroup;

			for( k=0; k<subgroups; ++k ) {
				INT kpart  = ListPtr( ComponentPart, &UNIFAC.MixCompressedParts, k )->data.mainGroup;

				if( !IsInteractionPresent( Maingroups[ mpart * ( maxMainGroup+1 ) + kpart ] ) ) {

					if( UNIFAC.numMissing < ARRAYSIZE( UNIFAC.missing ) ) {
						MissingInteraction* missing = UNIFAC.missing + UNIFAC.numMissing;

						missing->mg1 = mpart;
						missing->mg2 = kpart;
					}

					++UNIFAC.numMissing;
				}
			}
		}
	}
}

/// simulation functions now
static VOID UNIFAC_CompositionDependent( ) {		// all the temperature independent parameters
	
	UINT j,k,simcount, subgroups;
	SimulatedComponent* simulated;
	IndexedComponent* indexed;

	simcount = ListSize( &Simulated );
	subgroups = ListSize( &UNIFAC.MixCompressedParts );

	UNIFAC.J_denom = 0.f;
	UNIFAC.L_denom = 0.f;

	for( j=0; j<simcount; ++j ) {
		simulated = ListPtr( SimulatedComponent, &Simulated, j );
		indexed   = simulated->data;

		FLOAT x_i = simulated->x_i;

		UNIFAC.J_denom += x_i * indexed->r;
		UNIFAC.L_denom += x_i * indexed->q;

		SimulatedPart* simparts = simulated->simulated_parts;

		for( k=0; k<subgroups; ++k ) {
			ComponentPart* part = ListPtr( ComponentPart, &UNIFAC.MixCompressedParts, k );
			
			FLOAT* eki	= UNIFAC.eki + j*subgroups + k;
			FLOAT val	= simparts[ k ].v_k * part->data.Q_k / indexed->q;
			*eki		= val;
		}
	}

	for( k=0; k<subgroups; ++k ) {
		FLOAT numerator, denominator;

		numerator = 0.f;
		denominator = 0.f;

		for( j=0; j<simcount; ++j ) {
			simulated = ListPtr( SimulatedComponent, &Simulated, j );
			indexed   = simulated->data;

			FLOAT product = simulated->x_i * indexed->q;
			FLOAT* eki	  = UNIFAC.eki + j*subgroups + k;

			numerator += product * ( *eki );
			denominator += product;
		}

		FLOAT* thetak = UNIFAC.thetak + k;
		if( fabsf( denominator ) > FLT_EPSILON )
			 *thetak = numerator / denominator;
		else *thetak = 0.f;
	}
}

static VOID UNIFAC_TemperatureDependent( FLOAT T, BOOL useAltTemp ) {	//

	UINT m,k, subgroups;
	INT maxMainGroup;
	FLOAT T_recip;

	maxMainGroup = GetMaxIndexableMainGroup( );
	subgroups = ListSize( &UNIFAC.MixCompressedParts );
	T_recip = 1.f/T;

	FLOAT* base_tmk, *base_bik, *base_sk;
	if( !useAltTemp ) {
		base_tmk = UNIFAC.tmk_0;
		base_bik = UNIFAC.bik_0;
		base_sk = UNIFAC.sk_0;
	}
	else {
		base_tmk = UNIFAC.tmk_1;
		base_bik = UNIFAC.bik_1;
		base_sk = UNIFAC.sk_1;
	}

	for( m=0; m<subgroups; ++m ) {
		INT mpart = ListPtr( ComponentPart, &UNIFAC.MixCompressedParts, m )->data.mainGroup;

		for( k=0; k<subgroups; ++k ) {
			INT kpart  = ListPtr( ComponentPart, &UNIFAC.MixCompressedParts, k )->data.mainGroup;
			FLOAT* tmk = base_tmk + m*subgroups + k;

			FLOAT amk = Maingroups[ mpart * ( maxMainGroup+1 ) + kpart ].fval;
			*tmk = expf( -amk * T_recip );
		}
	}
	
	// now build b_ik

	UINT i, simcount;
	SimulatedComponent* simulated;

	simcount = ListSize( &Simulated );

	for( i=0; i<simcount; ++i ) {
		simulated = ListPtr( SimulatedComponent, &Simulated, i );

		for( k=0; k<subgroups; ++k ) {
			FLOAT sum = 0.f;

			// transposed compared to reference
			FLOAT* bik = base_bik + i*subgroups + k;

			for( m=0; m<subgroups; ++m ) {

				FLOAT* emi = UNIFAC.eki + i*subgroups + m;
				FLOAT* tmk = base_tmk + m*subgroups + k;
				sum = sum + ( ( *emi ) * ( *tmk ) );
			}

			*bik = sum;
		}
	}

	// finally, sk (thetam is not temp dependent, hence the different order)

	for( k=0; k<subgroups; ++k ) {
		FLOAT sum = 0.f;

		FLOAT* sk = base_sk + k;

		for( m=0; m<subgroups; ++m ) {

			FLOAT* thetam = UNIFAC.thetak + m;
			FLOAT* tmk = base_tmk + m*subgroups + k;

			sum = sum + ( ( *thetam ) * ( *tmk ) );
		}

		*sk = sum;
	}
}

static FLOAT LiquidPhaseActivityCoeff( UINT i, SimulatedComponent* isim, FLOAT T, BOOL useAltTemp ) {
	UNREFERENCED_PARAMETER( T );

	IndexedComponent* indexed;
	indexed = isim->data;

	// combinatorial contribution
	FLOAT lnY_C;
	{
		FLOAT J_i, L_i;

		J_i = indexed->r / UNIFAC.J_denom;
		L_i = indexed->q / UNIFAC.L_denom;

		lnY_C = 1.f - J_i + ln( J_i ) - 5.f*indexed->q * ( 1.f - J_i/L_i + ln( J_i/L_i ) );
	}

	// residual contribution
	FLOAT lnY_R;
	{
		UINT k, subgroups;
		subgroups = ListSize( &UNIFAC.MixCompressedParts );

		FLOAT *base_bik, *base_sk;
		if( !useAltTemp ) {
			base_bik = UNIFAC.bik_0;
			base_sk = UNIFAC.sk_0;
		}
		else {
			base_bik = UNIFAC.bik_1;
			base_sk = UNIFAC.sk_1;
		}

		FLOAT sum = 0.f;

		for( k=0; k<subgroups; ++k ){

			FLOAT* thetak	= UNIFAC.thetak + k;
			FLOAT* sk		= base_sk + k;
			FLOAT* bik		= base_bik + i*subgroups + k;
			FLOAT* eki		= UNIFAC.eki + i*subgroups + k;

			FLOAT ratio = *sk;
			if( fabsf( ratio ) > FLT_EPSILON )
				ratio = *bik / ratio;
			else ratio = 0.f;

			FLOAT term = ( *thetak ) * ratio - ( *eki ) * ln( ratio );
			sum = sum + term;
		}

		lnY_R = indexed->q * ( 1.f - sum );
	}

	return expf( lnY_C + lnY_R );
}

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

	for( n=0; n<6; ++n ) {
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

		if( fabsf( du_dt ) <= FLT_EPSILON )
			break;

		deltaT	= -u/du_dt;
		T		= T + deltaT;

		// converged
		if( fabsf( deltaT ) < 0.25f )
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

#ifdef UseBisectionAccel
	FLOAT fAccelCounter = 0.f;
#endif

	// 500 / 2^10 ~= width of 0.5 degC

	for( n=0; n<10; ++n ) {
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

		#ifdef UseBisectionAccel
			// changed direction, reset
			if( fAccelCounter > 0 ) {
				fAccelCounter = 0;
				frac = 0.5f;
			}
			else {
				--fAccelCounter;
				if( fabsf( fAccelCounter ) > 1.f && frac != 0.9f ) {
					frac = FRemapClamped( fAccelCounter, -2.f, -5.f, 0.6f, 0.9f );
				}
				else {
					Assert( frac == 0.5f || frac == 0.9f );
				}
			}
		#endif 
		}
		else {
			b = T;

		#ifdef UseBisectionAccel
			// changed direction, reset
			if( fAccelCounter < 0 ) {
				fAccelCounter = 0;
				frac = 0.5f;
			}
			else {
				++fAccelCounter;
				if( fabsf( fAccelCounter ) > 1.f && frac != 0.1f ) {
					frac = FRemapExtrapolate( fAccelCounter, 2.f, 5.f, 0.4f, 0.1f );
				}
				else {
					Assert( frac == 0.5f || frac == 0.1f );
				}
			}
		#endif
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

	simcount = ListSize( &Simulated );

	FLOAT A, B, C, D, E, F, G, H, EF, GH, TplusC, x_i;
	FLOAT pureU, puredu_dt, pureFugacity;
	FLOAT mixU, mixdu_dt, deltaT, guessT, T;
	UINT n;

	guessT = 0.f;

	// first, calculate an initial guess

	for( it=0; it<simcount; ++it ) {
		sim = ListPtr( SimulatedComponent, &Simulated, it );
		i	= sim->data;
		x_i = sim->x_i;
		if( x_i <= 0.f ) {
			sim->y_i = 0.f;		// compute this up here, it'll be skipped in the code below.
			continue;
		}

		guessT += x_i * i->simt_bp->bpDegC_Or_K;		// (in K)
	}

	T = guessT;

	for( n=0; n<6; ++n ) {

		// fugacity = sum( x_i * Vapour P expression )
		// derivative = sum( x_i * pure component derivative )

		mixU = -P;
		mixdu_dt = 0.f;

		for( it=0; it<simcount; ++it ) {
			sim = ListPtr( SimulatedComponent, &Simulated, it );
			i	= sim->data;
			x_i = sim->x_i;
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

		deltaT	= -mixU/mixdu_dt;
		T		= T + deltaT;

		// converged
		// (technically composition is outdated)
		if( fabsf( deltaT ) < 0.25f ) {
			UNIFAC.prevBPDeviation = T - guessT;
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

#ifdef UseBisectionAccel
	FLOAT fAccelCounter = 0.f;
#endif

	// 100 / 2^7 ~= width of 0.8 degC

	for( n=0; n<10; ++n ) {
		
		T		= a + (b-a)*frac;
		mixU	= -P;

		for( it=0; it<simcount; ++it ) {
			sim = ListPtr( SimulatedComponent, &Simulated, it );
			i	= sim->data;
			x_i = sim->x_i;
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

		#ifdef UseBisectionAccel
			// changed direction, reset
			if( fAccelCounter > 0 ) {
				fAccelCounter = 0;
				frac = 0.5f;
			}
			else {
				--fAccelCounter;
				if( fabsf( fAccelCounter ) > 1.f && frac != 0.9f ) {
					frac = FRemapClamped( fAccelCounter, -2.f, -5.f, 0.6f, 0.9f );
				}
				else {
					Assert( frac == 0.5f || frac == 0.9f );
				}
			}
		#endif 
		}
		else {
			b = T;

		#ifdef UseBisectionAccel
			// changed direction, reset
			if( fAccelCounter < 0 ) {
				fAccelCounter = 0;
				frac = 0.5f;
			}
			else {
				++fAccelCounter;
				if( fabsf( fAccelCounter ) > 1.f && frac != 0.1f ) {
					frac = FRemapExtrapolate( fAccelCounter, 2.f, 5.f, 0.4f, 0.1f );
				}
				else {
					Assert( frac == 0.5f || frac == 0.1f );
				}
			}
		#endif
		}
	}

	// just use a simple average here always
	// (technically composition is outdated)
	T = (a+b)*0.5f;
	UNIFAC.prevBPDeviation = T - guessT;

	return T;
}

static FLOAT UNIFACSolutionBP( FLOAT P, FLOAT lnP ) {

	UNREFERENCED_PARAMETER( lnP );

	SimulatedComponent* sim;
	IndexedComponent* i;
	UINT it, simcount;

	simcount = ListSize( &Simulated );

	FLOAT A, B, C, D, E, F, G, H, EF, GH, TplusC, x_i;
	FLOAT pureU, pureFugacity;
	FLOAT mixU, guessT, T;
	UINT n;

	guessT = 0.f;

	// first, calculate an initial guess

	for( it=0; it<simcount; ++it ) {
		sim = ListPtr( SimulatedComponent, &Simulated, it );
		i	= sim->data;
		x_i = sim->x_i;
		if( x_i <= 0.f ) {
			sim->y_i = 0.f;		// compute this up here, it'll be skipped in the code below.
			continue;
		}

		guessT += sim->x_i * i->simt_bp->bpDegC_Or_K;		// (in K)
	}

	T = guessT;

	//
	// Newton method
	//

	{
		FLOAT mixdu_dt, puredu_dt, deltaT;
		FLOAT stepDir, TStepped, pureUStepped, TplusCStepped, pureFugacityStepped;

		// go in the direction we expect (not a big source of error anyway)
		stepDir = copysignf( 0.25f, UNIFAC.prevBPDeviation );
		if( fabsf( stepDir ) <= FLT_EPSILON )
			stepDir = 0.25f;

		for( n=0; n<6; ++n ) {

			// fugacity = sum( a_i * x_i * Vapour P expression )
			// derivative is evaluated numerically by stepping in the direction we expect the solution to move

			mixU = -P;
			mixdu_dt = 0.f;

			TStepped = T + stepDir;

			// fill out normal and alternative (stepped) temperature parameters
			UNIFAC_TemperatureDependent( T, FALSE );
			UNIFAC_TemperatureDependent( TStepped, TRUE );

			for( it=0; it<simcount; ++it ) {
				sim = ListPtr( SimulatedComponent, &Simulated, it );
				i	= sim->data;
				x_i = sim->x_i;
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

				pureFugacity		= pureFugacity * LiquidPhaseActivityCoeff( it, sim, T, FALSE );
				pureFugacityStepped = pureFugacityStepped * LiquidPhaseActivityCoeff( it, sim, TStepped, TRUE );

				// numerical derivative
				puredu_dt		= ( pureFugacityStepped - pureFugacity ) / stepDir;
				sim->y_i		= pureFugacity / P;

				mixU		= mixU + pureFugacity;
				mixdu_dt	= mixdu_dt + puredu_dt;
			}

			deltaT	= -mixU/mixdu_dt;
			T		= T + deltaT;

			// converged
			// (technically composition is outdated)
			if( fabsf( deltaT ) < 0.25f ) {
				UNIFAC.prevBPDeviation = T - guessT;
				return T;
			}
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

#ifdef UseBisectionAccel
	FLOAT fAccelCounter = 0.f;
#endif

	// 100 / 2^7 ~= width of 0.8 degC

	for( n=0; n<10; ++n ) {

		T		= a + (b-a)*frac;
		mixU	= -P;

		UNIFAC_TemperatureDependent( T, FALSE );

		for( it=0; it<simcount; ++it ) {
			sim = ListPtr( SimulatedComponent, &Simulated, it );
			i	= sim->data;
			x_i = sim->x_i;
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

			pureFugacity	= LiquidPhaseActivityCoeff( it, sim, T, FALSE ) * x_i * expf( pureU );
			sim->y_i		= pureFugacity / P;
			mixU			= mixU + pureFugacity;
		}

		// if we keep having to move one bound, 
		// then it means the solution is probably close to the other one
		// so, increase or decrease frac (accel counter)
		if( mixU < 0.f ) {
			a = T;

		#ifdef UseBisectionAccel
			// changed direction, reset
			if( fAccelCounter > 0 ) {
				fAccelCounter = 0;
				frac = 0.5f;
			}
			else {
				--fAccelCounter;
				if( fabsf( fAccelCounter ) > 1.f && frac != 0.9f ) {
					frac = FRemapClamped( fAccelCounter, -2.f, -5.f, 0.6f, 0.9f );
				}
				else {
					Assert( frac == 0.5f || frac == 0.9f );
				}
			}
		#endif 
		}
		else {
			b = T;

		#ifdef UseBisectionAccel
			// changed direction, reset
			if( fAccelCounter < 0 ) {
				fAccelCounter = 0;
				frac = 0.5f;
			}
			else {
				++fAccelCounter;
				if( fabsf( fAccelCounter ) > 1.f && frac != 0.1f ) {
					frac = FRemapExtrapolate( fAccelCounter, 2.f, 5.f, 0.4f, 0.1f );
				}
				else {
					Assert( frac == 0.5f || frac == 0.1f );
				}
			}
		#endif
		}
	}

	// just use a simple average here always
	// (technically composition is outdated)
	T = (a+b)*0.5f;
	UNIFAC.prevBPDeviation = T - guessT;

	return T;
}

static VOID NormalizeVapourComposition( ) {
	
	UINT i,count;
	SimulatedComponent* simulated;
	FLOAT vapSum;

	count = ListSize( &Simulated );
	vapSum = 0.f;

	for( i=0; i<count; ++i ) {
		simulated = ListPtr( SimulatedComponent, &Simulated, i );
		vapSum = vapSum +simulated->y_i;
	}

	if( vapSum <= FLT_EPSILON ) {
		Assert( FALSE );
		return;
	}

	for( i=0; i<count; ++i ) {
		simulated = ListPtr( SimulatedComponent, &Simulated, i );
		simulated->y_i = simulated->y_i / vapSum;
	}
}

static VOID AllocGraphEntries( LineID id, GraphLine* tmp, BOOL altYAxis ) {

	tmp->id			= id;
	tmp->renderSlot = GraphIDToRenderSlot( id );
	tmp->altYAxis	= altYAxis;

	GraphLines.size += 2;

	*ListPtr( GraphLine, &GraphLines, id ) = *tmp;
	*ListPtr( GraphLine, &GraphLines, id + LINE_COMPLEMENT ) = *tmp;
}

static GraphLine* GetGraphLine( LineID id ) {

	GraphLine* gl0 = ListPtr( GraphLine, &GraphLines, id );
	GraphLine* gl1 = ListPtr( GraphLine, &GraphLines, id + LINE_COMPLEMENT );

	GraphLine* gl = gl0->inUse ? gl1 : gl0;
	Assert( !gl->inUse );
	Assert( gl->id == id );

	// clear the contents, we're going to rebuild them
	ListClearMaintainAlloc( &gl->points, LIST_PRIORITY_BACK );
	gl->maxYVal = -FLT_MAX;
	gl->minYVal = FLT_MAX;

	gl->inUse = TRUE;
	gl->simCounter = LocalSimulation;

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
	paper->rnumMissing = UNIFAC.numMissing;
	if( UNIFAC.numMissing > 0 ) {
		UINT clampedMissing = UNIFAC.numMissing;
		if( clampedMissing > ARRAYSIZE( UNIFAC.missing ) )
			clampedMissing = ARRAYSIZE( UNIFAC.missing );

		memcpy_s( paper->rmissing, sizeof( paper->rmissing ), UNIFAC.missing, sizeof( MissingInteraction ) * clampedMissing );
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

		if( elem->simCounter != LocalSimulation ) {
			elem->inUse = FALSE;
			*pelem = NULL;
		}
	}

	*needsClear = FALSE;
}

static VOID ComputeVLE( SimulatedComponent* coi, FLOAT initialWeight, FLOAT initialMols, FLOAT P, FLOAT lnP, BOOL* needsClearVLE ) {
	UNREFERENCED_PARAMETER( initialWeight );

	GraphLine* ideal_xt, *ideal_yt, *UNIFAC_xt, *UNIFAC_yt;

	//
	// first, get the graphs
	// do it up here so we'll clear the VLE plot if we don't have a valid VLE to plot (e.g. only 1 component)
	//

	if( ( LocalCompute & COMPUTE_IDEAL_VLE ) && !( SimulationComputed & COMPUTE_IDEAL_VLE ) ) {
		ideal_xt = GetGraphLine( IDEAL_VLE_T_X );
		ideal_yt = GetGraphLine( IDEAL_VLE_T_Y );
	}
	else {
		ideal_xt = NULL;
		ideal_yt = NULL;
	}

	// NOTE: if you acquire a graph line, you must flush it!!
	if( ( LocalCompute & COMPUTE_UNIFAC_VLE ) && !( SimulationComputed & COMPUTE_UNIFAC_VLE ) ) {
		UNIFAC_xt = GetGraphLine( UNIFAC_VLE_T_X );
		UNIFAC_yt = GetGraphLine( UNIFAC_VLE_T_Y );
	}
	else {
		UNIFAC_xt = NULL;
		UNIFAC_yt = NULL;
	}

	if( !ideal_xt && !UNIFAC_xt )
		return;

	UINT i, simcount;
	SimulatedComponent *simulated;

	simcount = ListSize( &Simulated );

	FLOAT nonCOIMolSum = 0.f;

	for( i=0; i<simcount; ++i ) {
		simulated = ListPtr( SimulatedComponent, &Simulated, i );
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

		for( UINT isIdeal=0; isIdeal<2; ++isIdeal ) {

			GraphLine* x_t, *y_t;
			if( isIdeal ) {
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

			UNIFAC.prevBPDeviation = UNIFAC.initialVLEDeviation;

			while( coiXi < 1.f ) {

				// setup compositions
				coi->x_i = coiXi;

				for( i=0; i<simcount; ++i ) {
					simulated = ListPtr( SimulatedComponent, &Simulated, i );
					if( simulated == coi )
						continue;

					// hold other components in fixed proportion while COI is varied
					simulated->x_i = ( simulated->mols / nonCOIMolSum ) * ( 1.f - coiXi );
				}

				dataPoint.X = FClamp( 100.f * coiXi, 0.f, 100.f );

				for( UINT plate=0; plate < LocalPlates; ++plate ) {
					if( isIdeal ) {
						dataPoint.Y = IdealSolutionBP( P, lnP ) - 273.15f;
					}
					else {
						UNIFAC_CompositionDependent( );
						dataPoint.Y = UNIFACSolutionBP( P, lnP ) - 273.15f;

						if( coiXi <= FLT_EPSILON )
							UNIFAC.initialVLEDeviation = UNIFAC.prevBPDeviation;
					}

					NormalizeVapourComposition( );
					
					if( plate < (LocalPlates-1) ) {
						for( i=0; i<simcount; ++i ) {
							simulated = ListPtr( SimulatedComponent, &Simulated, i );
							simulated->x_i = simulated->y_i;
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
	if( TryAcquireSRWLockExclusive( &VLE.lock ) ) {
		if( ideal_xt ) {
			FlushGraphLine( &VLE, ideal_xt );
			FlushGraphLine( &VLE, ideal_yt );
		}
		if( UNIFAC_xt ) {
			FlushGraphLine( &VLE, UNIFAC_xt );
			FlushGraphLine( &VLE, UNIFAC_yt );
		}

		// this should not catch anything
		OnAcquireGraphLock( &VLE, needsClearVLE );

		ReleaseSRWLockExclusive( &VLE.lock );
	}
	// else, we'll do some more computations and flush later
	else {
		if( ideal_xt ) {
			ListPushBack( &VLELinesPending, LINE_VLE_COUNT*NUM_THERMO_MODELS, LIST_PRIORITY_BACK, &ideal_xt );
			ListPushBack( &VLELinesPending, LINE_VLE_COUNT*NUM_THERMO_MODELS, LIST_PRIORITY_BACK, &ideal_yt );
		}
		if( UNIFAC_xt ) {
			ListPushBack( &VLELinesPending, LINE_VLE_COUNT*NUM_THERMO_MODELS, LIST_PRIORITY_BACK, &UNIFAC_xt );
			ListPushBack( &VLELinesPending, LINE_VLE_COUNT*NUM_THERMO_MODELS, LIST_PRIORITY_BACK, &UNIFAC_yt );
		}
	}

	// restore x_i
	for( i=0; i<simcount; ++i ) {
		simulated = ListPtr( SimulatedComponent, &Simulated, i );
		simulated->x_i = simulated->mols / initialMols;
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

static VOID RunSimulation( SimulatedComponent* coi, FLOAT initialWeight, FLOAT initialMols, FLOAT P, FLOAT lnP, BOOL* needsClearDistillation ) {		// initial mols is always 1.0

	UINT i, simcount;
	IndexedComponent* indexed;
	SimulatedComponent *simulated;
	DataRecorder dr;

	BOOL computeIdeal, computeUNIFAC;
	computeIdeal = ( LocalCompute & COMPUTE_IDEAL_SIMULATION ) && !( SimulationComputed & COMPUTE_IDEAL_SIMULATION );
	computeUNIFAC = ( LocalCompute & COMPUTE_UNIFAC_SIMULATION ) && !( SimulationComputed & COMPUTE_UNIFAC_SIMULATION );

	if( !computeIdeal && !computeUNIFAC )
		return;

	simcount = ListSize( &Simulated );

	dr.coi				= coi;
	dr.initialWeight	= initialWeight;
	dr.initialMols		= initialMols;

	if( coi )
		 dr.initialCOIWeight = coi->mols * coi->data->MW;
	else dr.initialCOIWeight = 0.f;

	CONST FLOAT CoarseStepSize		= initialMols / 200.f;		// mols
	CONST FLOAT CoarseMolsRecord	= initialMols / 20.f;
	CONST FLOAT CoarseFineCutoff	= initialMols * 0.2f;		// solution becomes unstable near the end
	CONST FLOAT FineStepSize		= CoarseStepSize / 5.f;		// mols
	CONST FLOAT FineMolsRecord		= FineStepSize;
	CONST UINT MaximumRecord		= 8 + ( UINT ) ( roundf( ( initialMols-CoarseFineCutoff ) / CoarseMolsRecord ) + roundf( ( CoarseFineCutoff ) / FineMolsRecord ) );	

	for( UINT isIdeal=0; isIdeal<2; ++isIdeal ) {
		if( isIdeal ) {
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

		while( TRUE ) {

			// this also drops in vapour composition
			FLOAT bp;
			
			for( UINT plate=0; plate < LocalPlates; ++plate ) {
				if( isIdeal ) {
					bp = IdealSolutionBP( P, lnP );
				}
				else {
					UNIFAC_CompositionDependent( );
					bp = UNIFACSolutionBP( P, lnP );
				}

				NormalizeVapourComposition( );

				if( plate < (LocalPlates-1) ) {
					for( i=0; i<simcount; ++i ) {
						simulated = ListPtr( SimulatedComponent, &Simulated, i );
						simulated->x_i = simulated->y_i;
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
				simulated	= ListPtr( SimulatedComponent, &Simulated, i );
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
				simulated	= ListPtr( SimulatedComponent, &Simulated, i );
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
				simulated	= ListPtr( SimulatedComponent, &Simulated, i );
				simulated->x_i = simulated->mols / mixMols;
			}

			dr.MolsSinceRecord += StepSize;

			++numStepsRan;
			PrevMixWeight = mixWeight;
			PrevMixMols = mixMols;
		}

		Assert( numStepsRan>0 );	// ??

		// are we gonna do another iteration? if so, restore
		if( isIdeal < (2-1) ) {

			for( i=0; i<simcount; ++i ) {
				simulated	= ListPtr( SimulatedComponent, &Simulated, i );
				simulated->mols = simulated->backupMols;
				simulated->x_i  = simulated->mols / initialMols;
			}
		}

		ListPushBack( &DistillationLinesPending, LINE_DISTILLATION_COUNT*NUM_THERMO_MODELS, LIST_PRIORITY_BACK, &dr.t );
		ListPushBack( &DistillationLinesPending, LINE_DISTILLATION_COUNT*NUM_THERMO_MODELS, LIST_PRIORITY_BACK, &dr.xwt );
		ListPushBack( &DistillationLinesPending, LINE_DISTILLATION_COUNT*NUM_THERMO_MODELS, LIST_PRIORITY_BACK, &dr.ywt );
		ListPushBack( &DistillationLinesPending, LINE_DISTILLATION_COUNT*NUM_THERMO_MODELS, LIST_PRIORITY_BACK, &dr.recovery );
		ListPushBack( &DistillationLinesPending, LINE_DISTILLATION_COUNT*NUM_THERMO_MODELS, LIST_PRIORITY_BACK, &dr.dstlwt );
	}

	// if we can write the results right now, do that
	if( TryAcquireSRWLockExclusive( &Distillation.lock ) ) {
		UINT count = ListSize( &DistillationLinesPending );
		for( i=0; i<count; ++i ) {
			FlushGraphLine( &Distillation, *ListPtr( GraphLine*, &DistillationLinesPending, i ) );
		}

		// this should not catch anything
		OnAcquireGraphLock( &Distillation, needsClearDistillation );

		ReleaseSRWLockExclusive( &Distillation.lock );
		ListClearMaintainAlloc( &DistillationLinesPending, LIST_PRIORITY_BACK );
	}
	// else, just leave DistillationLinesPending hanging
}

static VOID AddToSimulatedList( IndexedComponent* indexed, FLOAT weight ) {

#ifdef UNIFAC_TEST
	if( !wcscmp( indexed->name, L"C7 (heptane)" ) ) 
		;
	else if( !wcscmp( indexed->name, L"Diethylamine" ) )
		;
	else return;
#endif

	SimulatedComponent tmp;

	// add to simulation list, will normalise later
	tmp.data = indexed;
	tmp.mols  = weight;
	// tmp.x_i, y_i, backupMols
	tmp.simulated_parts = NULL;		// will assign and build later

	ListPushBack( &Simulated, 8, LIST_PRIORITY_BACK, &tmp );
}

static DWORD WINAPI SimulationThread( LPVOID lpParam ) {
	UNREFERENCED_PARAMETER( lpParam );

	while( TRUE ) {
		WaitForSingleObject( hSimulationEvent, INFINITE );

		IndexedComponent* indexed;
		SimulatedComponent* simulated;
		BOOL needsCompute, needsClearDistillation, needsClearVLE;
		UINT i, count;
		INT sumWeight;

		needsClearDistillation = FALSE;
		needsClearVLE = FALSE;

		AcquireSRWLockShared( &ReqSimulationLock );
		{
			if( ReqSimulation == SIMULATION_PENDING_SHUTDOWN ) {
				ReleaseSRWLockShared( &ReqSimulationLock );
				break;
			}

			needsCompute = ( ReqSimulation != LocalSimulation ) || ( ( ReqCompute & SimulationComputed ) != ReqCompute );

			if( needsCompute ) {
				if( ReqSimulation != LocalSimulation ) {
					SimulationComputed = COMPUTE_NONE;
					needsClearDistillation = TRUE;
					needsClearVLE = TRUE;
				}
				// otherwise, we can hold onto our previous computations since the simulation did not change
				// the user just asked to see more stuff

				LocalSimulation	= ReqSimulation;
				LocalPressure	= ReqSimP;
				LocalCOI		= ReqCOI;
				LocalPlates		= ReqPlates;
				LocalCompute	= ( RequestedComputation ) ( ReqCompute | SimulationComputed );		// (the or doesn't really matter here)

				// would be better to have some of this outside of lock, but not a big deal

				ListClearMaintainAlloc( &Simulated, LIST_PRIORITY_BACK );
				
				count = ListSize( &Indexed );
				sumWeight = 0;

				for( i=0; i<count; ++i ) {
					if( i == BalanceComponent )
						continue;

					indexed = ListPtr( IndexedComponent, &Indexed, i );
					if( indexed->input_weight > 0 ) {
						sumWeight = sumWeight + indexed->input_weight;
						AddToSimulatedList( indexed, indexed->input_weight );
					}
				}
				
				if( BalanceComponent >= 0 && BalanceComponent < count && sumWeight < 100 ) {
					indexed = ListPtr( IndexedComponent, &Indexed, BalanceComponent );
					AddToSimulatedList( indexed, 100.f - sumWeight );
					sumWeight = 100;
				}

				// for simulated components
				needsCompute	  = sumWeight > 0;
			}
		}
		ReleaseSRWLockShared( &ReqSimulationLock );

		count = ListSize( &Simulated );

		if( !needsCompute && !needsClearDistillation && !needsClearVLE ) 
			continue;

		if( needsCompute ) {
			FLOAT fSumMoles	 = 0.f;

			// now convert the weights to mol fracs

			for( i=0; i<count; ++i ) {
				simulated = ListPtr( SimulatedComponent, &Simulated, i );
				indexed   = simulated->data;

				// no need to normalise to weight directly since we do that below
				FLOAT mols = simulated->mols / indexed->MW;

				simulated->mols = mols;
				fSumMoles = fSumMoles + mols;
			}

			for( i=0; i<SubGroup_MaxIndexable+1; ++i ) {
				UNIFAC.MixLinearParts[ i ].v_k = 0;
			}

			CONST IndexedComponent* indexeddata0	= ListPtr( IndexedComponent, &Indexed, 0 );
			CONST SubgroupData* subdata0			= ListPtr( SubgroupData, &SubgroupsInternal, 0 );

			SimulatedComponent* coi;
			FLOAT initMixtureWeight, initMixtureMols;
			FLOAT P, lnP;

			initMixtureWeight = 0.f;
			initMixtureMols = 0.f;
			coi = NULL;
			P	= LocalPressure;
			lnP = ln( P );		// always compute, needed for RunSimulation

			for( i=0; i<count; ++i ) {
				simulated = ListPtr( SimulatedComponent, &Simulated, i );
				indexed = simulated->data;

				FLOAT imols = simulated->mols / fSumMoles;

				simulated->x_i	= imols;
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
					UNIFAC.MixLinearParts[ file->data - subdata0 ].v_k += file->v_k;
				}

				// update pure BP cache, since it's needed for initial guesses
				UNIFAC_CacheComponentBP( indexed, indexed->simt_bp, P, &lnP, InDegK );

				UINT coiMapIndex = indexed - indexeddata0;
				if( coiMapIndex == LocalCOI ) {
					Assert( !coi );
					coi = simulated;
				}

			#ifdef UNIFAC_TEST
				// enforce correct mol fracs for liq phase activity verification
				if( !wcscmp( indexed->name, L"C7 (heptane)" ) ) 
					simulated->x_i = simulated->mols = simulated->backupMols = 0.6f;
				else if( !wcscmp( indexed->name, L"Diethylamine" ) )
					simulated->x_i = simulated->mols = simulated->backupMols = 0.4f;
				else simulated->x_i = simulated->mols = simulated->backupMols = 0.f;
			#endif
			}

			// some UNIFAC code will run, must setup memory
			if( ( LocalCompute & ( COMPUTE_UNIFAC_SIMULATION | COMPUTE_UNIFAC_VLE ) ) &&	
				( ( SimulationComputed & ( COMPUTE_UNIFAC_SIMULATION | COMPUTE_UNIFAC_VLE ) ) != ( LocalCompute & ( COMPUTE_UNIFAC_SIMULATION | COMPUTE_UNIFAC_VLE ) ) ) ) 
			{
				UNIFAC_PartitionMemory( );
			}
		#ifdef _DEBUG
			else {
				UNIFAC.bik_0 = NULL;		// make sure we crash
			}
		#endif

			// test against reference material
		#ifdef UNIFAC_TEST
			if( ( LocalCompute & ( COMPUTE_UNIFAC_SIMULATION | COMPUTE_UNIFAC_VLE ) ) &&	
				( ( SimulationComputed & ( COMPUTE_UNIFAC_SIMULATION | COMPUTE_UNIFAC_VLE ) ) != ( LocalCompute & ( COMPUTE_UNIFAC_SIMULATION | COMPUTE_UNIFAC_VLE ) ) ) ) 
			{
				UNIFAC_CompositionDependent( );
				UNIFAC_TemperatureDependent( 308.15f, FALSE );

				Assert( count==2 );
				for( i=0; i<count; ++i ) {
					simulated = ListPtr( SimulatedComponent, &Simulated, i );
					indexed	  = simulated->data;

					FLOAT activity	= LiquidPhaseActivityCoeff( i, simulated, 308.15f, FALSE );
					if( !wcscmp( indexed->name, L"C7 (heptane)" ) ) {
						Assert( fabsf( activity - 1.047f ) < 0.001f );
					}
					else if( !wcscmp( indexed->name, L"Diethylamine" ) ) {
						Assert( fabsf( activity - 1.133f ) < 0.001f );
					}
				}
			}
		#endif

			if( needsClearDistillation && !ListSize( &Distillation.lines ) )
				needsClearDistillation = FALSE;
			if( needsClearVLE && !ListSize( &VLE.lines ) )
				needsClearVLE = FALSE;

			ComputeVLE( coi, initMixtureWeight, initMixtureMols, P, lnP, &needsClearVLE );
			RunSimulation( coi, initMixtureWeight, initMixtureMols, P, lnP, &needsClearDistillation );

			SimulationComputed = ( RequestedComputation ) ( LocalCompute | SimulationComputed );
		}

		//
		// flush out any computations
		//

		count = ListSize( &VLELinesPending );
		if( (count > 0) || needsClearVLE ) {
			AcquireSRWLockExclusive( &VLE.lock );

			for( i=0; i<count; ++i ) {
				FlushGraphLine( &VLE, *ListPtr( GraphLine*, &VLELinesPending, i ) );
			}
			OnAcquireGraphLock( &VLE, &needsClearVLE );

			ReleaseSRWLockExclusive( &VLE.lock );
			ListClearMaintainAlloc( &VLELinesPending, LIST_PRIORITY_BACK );
		}

		count = ListSize( &DistillationLinesPending );
		if( (count > 0) || needsClearDistillation ) {
			AcquireSRWLockExclusive( &Distillation.lock );

			for( i=0; i<count; ++i ) {
				FlushGraphLine( &Distillation, *ListPtr( GraphLine*, &DistillationLinesPending, i ) );
			}
			OnAcquireGraphLock( &Distillation, &needsClearDistillation );

			ReleaseSRWLockExclusive( &Distillation.lock );
			ListClearMaintainAlloc( &DistillationLinesPending, LIST_PRIORITY_BACK );
		}

		UI_QueuePaint( );
	}

	return 0;
}

/// globals
VOID UNIFAC_Entry( ) {
	ListConstruct( &Indexed, sizeof( IndexedComponent ) );
	ListConstruct( &Simulated, sizeof( SimulatedComponent ) );
	ListConstruct( &SubgroupsInternal, sizeof( SubgroupData ) );
	ListConstruct( &GraphLines, sizeof( GraphLine ) );
	ListConstruct( &DistillationLinesPending, sizeof( GraphLine* ) );
	ListConstruct( &VLELinesPending, sizeof( GraphLine* ) );
	HashMapConstruct( &SubgroupsLookup );
	Maingroups = NULL;
	BPMemory = NULL;

	ListConstruct( &UNIFAC.MixCompressedParts, sizeof( ComponentPart ) );
	ListConstruct( &UNIFAC.bytes, sizeof( BYTE ) );
	UNIFAC.LinearToCompressed = NULL;
	UNIFAC.MixLinearParts = NULL;
	UNIFAC.initialVLEDeviation = UNIFAC.initialSimulationDeviation = UNIFAC.prevBPDeviation = 0.1f;
	UNIFAC.numMissing = 0;

	ReqSimulation		= 0;
	ReqSimP				= 100.f;
	ReqCOI				= -1;
	ReqPlates			= 1;
	ReqCompute			= COMPUTE_NONE;
	BalanceComponent	= -1;
	ErrorBuffer[ 0 ]	= TEXT( '\0' );

	hSimulationEvent	= NULL;
	hSimulationThread	= NULL;

	LocalSimulation	= ReqSimulation;
	LocalPressure		= ReqSimP;
	LocalCOI			= ReqCOI;
	LocalPlates			= ReqPlates;
	LocalCompute		= ReqCompute;

	MainGroup_MaxIndexable = 0;
	SubGroup_MaxIndexable = 0;
	SimulationComputed = COMPUTE_NONE;

	// ReqSimulationLock
}

BOOL UNIFAC_Create( ) {
	pErrorMsg = TEXT( "UNIFAC error" );
	InitializeSRWLock( &ReqSimulationLock );

	hSimulationEvent = CreateEvent( NULL, FALSE, FALSE, NULL );
	if( hSimulationEvent == NULL )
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
		ListReserve( &GraphLines, count, LIST_PRIORITY_BACK, FALSE );
		AllocGraphEntries( IDEAL_SIM_T,				&tmp, normalYAxis );	AllocGraphEntries( UNIFAC_SIM_T,			&tmp, normalYAxis );
		AllocGraphEntries( IDEAL_SIM_COI_XWT,		&tmp, altYAxis );		AllocGraphEntries( UNIFAC_SIM_COI_XWT,		&tmp, altYAxis );
		AllocGraphEntries( IDEAL_SIM_COI_YWT,		&tmp, altYAxis );		AllocGraphEntries( UNIFAC_SIM_COI_YWT,		&tmp, altYAxis );
		AllocGraphEntries( IDEAL_SIM_COI_RECOVERY,	&tmp, altYAxis );		AllocGraphEntries( UNIFAC_SIM_COI_RECOVERY, &tmp, altYAxis );
		AllocGraphEntries( IDEAL_SIM_COI_DSTLWT,	&tmp, altYAxis );		AllocGraphEntries( UNIFAC_SIM_COI_DSTLWT,	&tmp, altYAxis );

		AllocGraphEntries( IDEAL_VLE_T_X,			&tmp, normalYAxis );	AllocGraphEntries( UNIFAC_VLE_T_X,			&tmp, normalYAxis );
		AllocGraphEntries( IDEAL_VLE_T_Y,			&tmp, normalYAxis );	AllocGraphEntries( UNIFAC_VLE_T_Y,			&tmp, normalYAxis );
	
		if( GraphLines.size != count )
			return FALSE;
	}

	pErrorMsg = TEXT( "Error reading " FILE_SUB_GROUPS );
	if( !ReadSubGroups( ) )
		return FALSE;

	pErrorMsg = TEXT( "Error reading " FILE_MAIN_GROUPS );
	if( !ReadMainGroups( ) )
		return FALSE;

	pErrorMsg = TEXT( "Error reading " FILE_COMPONENTS );
	if( !ReadComponents( ) )
		return FALSE;

	pErrorMsg = NULL;
	return TRUE;
}

VOID UNIFAC_Shutdown( ) {

	UINT i, count;

	if( Maingroups ) {
		INT maxMainGroup = GetMaxIndexableMainGroup( );
		memfree( ( maxMainGroup+1 ) * ( maxMainGroup+1 ) * sizeof( NumberToken ), Maingroups );
	}

	if( UNIFAC.LinearToCompressed ) {
		INT maxSubGroup = GetMaxIndexableSubGroup( );
		memfree( ( maxSubGroup+1 ) * ( sizeof( UINT ) + sizeof( ComponentPart ) ), UNIFAC.LinearToCompressed );
	}
	// 	UNIFAC.MixLinearParts is merged with this alloc

	if( BPMemory ) {
		count = ListSize( &Indexed );
		memfree( sizeof( CachedBP )*count*2 + 64, BPMemory );
	}

	count = ListSize( &Indexed );
	for( i=0; i<count; ++i ) {
		IndexedComponent* indexed = ListPtr( IndexedComponent, &Indexed, i );
		ListDeallocate( &indexed->file_parts );
		memfree( indexed->bytes_name, indexed->name );
	}

	count = ListSize( &GraphLines );
	for( i=0; i<count; ++i ) {
		GraphLine* line = ListPtr( GraphLine, &GraphLines, i );
		ListDeallocate( &line->points );
	}

	ListDeallocate( &Indexed );
	ListDeallocate( &Simulated );
	ListDeallocate( &SubgroupsInternal );
	ListDeallocate( &GraphLines );
	ListDeallocate( &DistillationLinesPending );
	ListDeallocate( &VLELinesPending );
	HashMapDeallocate( &SubgroupsLookup );

	ListDeallocate( &UNIFAC.MixCompressedParts );
	ListDeallocate( &UNIFAC.bytes );
	
	if( hSimulationEvent != NULL )
		CloseHandle( hSimulationEvent );
	if( hSimulationThread != NULL ) {
		Assert( FALSE );
		CloseHandle( hSimulationThread );
	}
	
	// shouldn't do anything, but just to be safe
	ReqSimulation = SIMULATION_PENDING_SHUTDOWN;
}

BOOL UNIFAC_LaunchSimulationThread( ) {

#ifdef UNIFAC_TEST
	UINT i,count;
	IndexedComponent* indexed;

	count = ListSize( &Indexed );

	for( i=0; i<count; ++i ) {
		indexed = ListPtr( IndexedComponent, &Indexed, i );

		// the simulation code forces the correct mol fracs for the test case
		if( !wcscmp( indexed->name, L"C7 (heptane)" ) ) 
			indexed->input_weight = 50.f;
		else if( !wcscmp( indexed->name, L"Diethylamine" ) )
			indexed->input_weight = 50.f;
	}

	UNIFAC_UpdateReqCOI( );
	ReqCompute = ( RequestedComputation ) ( COMPUTE_ALL );
	++ReqSimulation;

	if( hSimulationEvent )
		SetEvent( hSimulationEvent );
#endif

	hSimulationThread = CreateThread( NULL, 0, SimulationThread, NULL, 0, NULL );
	return hSimulationThread != NULL;
}

VOID UNIFAC_CacheComponentBP( IndexedComponent* i, CachedBP* bp, FLOAT P, FLOAT* lnP, BOOL degC ) {
	if( bp->P == P )
		return;

	if( *lnP == LnPNotComputed )
		*lnP = ln( P );

	FLOAT pureBp = PureComponentBP( i, P, *lnP );
	if( degC )
		pureBp -= 273.15f;

	bp->P = P;
	bp->bpDegC_Or_K = pureBp;
}

VOID UNIFAC_UpdateReqCOI( ) {
	if( rawSelectedCOI != -1 ) {
		ReqCOI = rawSelectedCOI;
		return;
	}

	// with no selection, default to MVC
	FLOAT P, lnP;
	P	= ReqSimP;
	lnP = LnPNotComputed;

	ReqCOI = -1;
	FLOAT minBP = FLT_MAX;

	UINT i,count;
	count = ListSize( &Indexed );

	// this may seem bad to do in here, but the UNIFAC thread will
	// have to do this computation anyway so hanging is not a problem

	for( i=0; i<count; ++i ) {
		IndexedComponent* indexed = ListPtr( IndexedComponent, &Indexed, i );

		if( i==BalanceComponent || indexed->input_weight>0 ) {
			CachedBP* cbp = indexed->uit_bp;
			UNIFAC_CacheComponentBP( indexed, cbp, P, &lnP, InDegC );

			// 
			if( minBP > cbp->bpDegC_Or_K ) {
				minBP = cbp->bpDegC_Or_K;
				ReqCOI = i;
			}
		}
	}
}
