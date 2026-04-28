#ifndef UNIFAC_H
#define UNIFAC_H
#include "main.h"
#include "list.h"

typedef struct {
	INT mainGroup;		// main group this belongs to
	FLOAT R_k, Q_k;		// relative volume and surface area
} SubgroupData;

typedef struct {
	SubgroupData* data;	// inside SubgroupsInternal
	INT v_k;			// number of times this subgroup appears in this component
} FilePart;

typedef struct {
	SubgroupData data;	// copy, not a pointer
	INT v_k;			// 
} ComponentPart;

typedef struct {
	INT mg1, mg2;		// main group indexes
} MissingInteraction;

#define MAX_MISSING_INTERACTIONS	( 8 )		// visualise this many missing interactions

typedef struct {

	INT input_weight;
	FLOAT MW;
	FLOAT A,B,C;	// antoine, with optional extension terms below
	FLOAT D_x_lnT;	//	D*ln(T)
	FLOAT E_x_TF;	//	E*T^F
	FLOAT F;		//	for the term above
	FLOAT G_x_TH;	//	G*T^H
	FLOAT H;		//	as with F
	BOOL hasExt;	//
	// all terms are converted for T in K, p in kPa, and log in base e
	// unless stated otherwise, these are always the units being worked with

	FLOAT r,q;					// sum of v_k * R_k of all parts
	List file_parts;			// FilePart
	PWCHAR name;				// on the heap
	UINT bytes_name;

	struct CachedBP* uit_bp;	// UI thread
	struct CachedBP* simt_bp;	// simulation thread
} IndexedComponent;

typedef struct CachedBP {
	FLOAT P, bpDegC_Or_K;		// user defines the units
} CachedBP;

typedef struct {
	INT v_k;
} SimulatedPart;

typedef struct {
	IndexedComponent* data;
	SimulatedPart* simulated_parts;
	FLOAT mols, x_i, backupMols;
	FLOAT y_i;			// temporary, used for storing predicted vapour composition
} SimulatedComponent;

#define SIMULATION_PENDING_SHUTDOWN ( UINT_MAX )

typedef enum {
	COMPUTE_UNIFAC_SIMULATION	= ( 1<<0 ),
	COMPUTE_IDEAL_SIMULATION	= ( 1<<1 ),

	COMPUTE_UNIFAC_VLE			= ( 1<<2 ),
	COMPUTE_IDEAL_VLE			= ( 1<<3 ),

	COMPUTE_NONE				= 0,
	COMPUTE_ALL					= UINT_MAX
} RequestedComputation;

/// threaded values
extern SRWLOCK	ReqSimulationLock;
extern UINT		ReqSimulation;				// counter, increments when simulation changes requiring recomputation
extern FLOAT	ReqSimP;					// pressure of simulation
extern INT		ReqCOI;						// computed component of interest (not the selected one, which the ui handles)
extern UINT		ReqPlates;					// number of ideal stages
extern RequestedComputation	ReqCompute;		// can be changed without incrementing ReqSimulation

extern List		Indexed;			// IndexedComponent; only input_weight is under the lock 
extern INT		BalanceComponent;

extern HANDLE hSimulationEvent;
extern HANDLE hSimulationThread;
///

extern VOID UNIFAC_Entry( );
extern BOOL UNIFAC_Create( );
extern VOID UNIFAC_Shutdown( );

#define LnPNotComputed	( FLT_MAX )
#define InDegC			( TRUE )
#define InDegK			( FALSE )

extern BOOL UNIFAC_LaunchSimulationThread( );
extern VOID UNIFAC_CacheComponentBP( IndexedComponent* i, CachedBP* bp, FLOAT P, FLOAT* lnP, BOOL degC );
extern VOID UNIFAC_UpdateReqCOI( );		// must be called with ReqSimulationLock acquired for write
#endif